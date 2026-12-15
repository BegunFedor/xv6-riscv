#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "elf.h"
#include "aslr.h"

static int loadseg(pde_t *, uint64, struct inode *, uint, uint);

// How many PT_LOAD segments a program may have.
#define MAXLOAD 8

// Where one PT_LOAD segment was placed in the new address space.
struct seg {
  uint64 vaddr;  // address in the ELF file
  uint64 memsz;  // size in memory
  uint64 off;    // offset in the file
  uint64 filesz; // bytes taken from the file
  int writable;  // PF_W
};

// map ELF permissions to PTE permission bits.
int
flags2perm(int flags)
{
  int perm = 0;
  if (flags & 0x1)
    perm = PTE_X;
  if (flags & 0x2)
    perm |= PTE_W;
  return perm;
}

// Write one 8-byte word into the memory of a page table that is not
// running yet. Unlike copyout() it also writes into pages whose PTE has
// no PTE_W: the kernel sees all physical memory anyway. va must be 8-byte
// aligned, so the word never crosses a page boundary.
// Returns 0 on success, -1 if the page is not mapped.
static int
poke64(pagetable_t pagetable, uint64 va, uint64 val)
{
  uint64 pa = walkaddr(pagetable, va);

  if (pa == 0 || va % 8 != 0)
    return -1;
  *(uint64 *)(pa + va % PGSIZE) = val;
  return 0;
}

// Apply the relocations of a position-independent program.
//
// The linker leaves in the dynamic section (PT_DYNAMIC) the address and
// the size of a table of relocations. Every entry says: "the 8 bytes at
// offset O must contain the load address plus A". This is the only kind
// of relocation we support (R_RISCV_RELATIVE): programs here have no
// shared libraries, so nothing has to be looked up by name.
//
//   *(bias + offset) = bias + addend
//
// segs[0..nseg) are the loaded segments (to find the file offset of the
// table and to check where we write). Returns 0 on success, -1 if the
// file needs something we do not support or is malformed.
static int
apply_relocs(pagetable_t pagetable, struct inode *ip, struct seg *segs,
             int nseg, uint64 bias, uint64 dyn_off, uint64 dyn_size)
{
  uint64 rela = 0, relasz = 0, relaent = 0;
  int have_rela = 0;
  struct elfdyn dyn;

  // 1. Read the dynamic section.
  if (dyn_size % sizeof(dyn) != 0 || dyn_size > 64 * sizeof(dyn))
    return -1;
  for (uint64 o = 0; o < dyn_size; o += sizeof(dyn)) {
    if (readi(ip, 0, (uint64)&dyn, dyn_off + o, sizeof(dyn)) != sizeof(dyn))
      return -1;
    if (dyn.tag == ELF_DT_NULL)
      break;
    switch (dyn.tag) {
    case ELF_DT_RELA:
      rela = dyn.val;
      have_rela = 1;
      break;
    case ELF_DT_RELASZ:
      relasz = dyn.val;
      break;
    case ELF_DT_RELAENT:
      relaent = dyn.val;
      break;
    case ELF_DT_NEEDED:
    case ELF_DT_REL:
    case ELF_DT_JMPREL:
    case ELF_DT_PLTRELSZ:
    case ELF_DT_TEXTREL:
    case ELF_DT_INIT:
    case ELF_DT_FINI:
      return -1; // needs a feature we do not have
    default:
      break; // symbol tables, hash tables, flags: not needed
    }
  }
  if (!have_rela || relasz == 0)
    return 0; // nothing to relocate
  if (relaent != sizeof(struct elfrela) || relasz % relaent != 0)
    return -1;

  // 2. Where is the table in the file? It lies inside one of the segments.
  uint64 table_off = 0;
  int found = 0;
  for (int i = 0; i < nseg; i++) {
    struct seg *s = &segs[i];
    if (rela >= s->vaddr && relasz <= s->filesz &&
        rela - s->vaddr <= s->filesz - relasz) {
      table_off = s->off + (rela - s->vaddr);
      found = 1;
      break;
    }
  }
  if (!found)
    return -1;

  // 3. Apply the entries, a few at a time (the kernel stack is small).
  struct elfrela buf[8];
  uint64 count = relasz / sizeof(struct elfrela);
  for (uint64 done = 0; done < count;) {
    uint64 n = count - done;
    if (n > 8)
      n = 8;
    if (readi(ip, 0, (uint64)buf, table_off + done * sizeof(struct elfrela),
              n * sizeof(struct elfrela)) != n * sizeof(struct elfrela))
      return -1;
    for (uint64 k = 0; k < n; k++) {
      struct elfrela *r = &buf[k];
      if ((r->info & 0xffffffffUL) != ELF_R_RISCV_RELATIVE || (r->info >> 32))
        return -1; // other kinds need symbols
      // The target must be inside the data of a writable segment.
      int ok = 0;
      for (int i = 0; i < nseg; i++) {
        struct seg *s = &segs[i];
        if (s->writable && s->memsz >= 8 && r->offset >= s->vaddr &&
            r->offset - s->vaddr <= s->memsz - 8) {
          ok = 1;
          break;
        }
      }
      if (!ok || poke64(pagetable, bias + r->offset, bias + r->addend) < 0)
        return -1;
    }
    done += n;
  }
  return 0;
}

// Check the headers of an ELF file and put its segments into pagetable.
// A position-independent program (ET_DYN) is moved to a random address,
// a program with fixed addresses (ET_EXEC) stays where the file says.
// On success *entry is the address of the first instruction and *top the
// end of the image (page aligned). Returns 0 or -1.
static int
load_image(pagetable_t pagetable, struct inode *ip, struct elfhdr *elf,
           uint64 *entry, uint64 *top)
{
  struct proghdr ph;
  struct seg segs[MAXLOAD];
  int nseg = 0, have_dyn = 0;
  uint64 dyn_off = 0, dyn_size = 0, low = 0, bias = 0, end = 0;
  int i, off;

  // The loader understands 64-bit little-endian RISC-V executables only.
  if (elf->elf[0] != ELF_CLASS64 || elf->elf[1] != ELF_LITTLE_END ||
      elf->machine != ELF_EM_RISCV)
    return -1;
  if (elf->type != ELF_ET_EXEC && elf->type != ELF_ET_DYN)
    return -1;
  if (elf->phentsize != sizeof(ph) || elf->phnum == 0 || elf->phnum > 16)
    return -1;

  // Pass 1: look at the program headers, remember the loadable segments.
  for (i = 0, off = elf->phoff; i < elf->phnum; i++, off += sizeof(ph)) {
    if (readi(ip, 0, (uint64)&ph, off, sizeof(ph)) != sizeof(ph))
      return -1;
    if (ph.type == ELF_PROG_DYNAMIC) {
      have_dyn = 1;
      dyn_off = ph.off;
      dyn_size = ph.filesz;
      continue;
    }
    if (ph.type != ELF_PROG_LOAD || ph.memsz == 0)
      continue;
    if (nseg == MAXLOAD)
      return -1;
    if (ph.memsz < ph.filesz || ph.vaddr + ph.memsz < ph.vaddr)
      return -1;
    if (ph.vaddr % PGSIZE != 0)
      return -1;
    // Segments must grow upwards and must not overlap in pages.
    if (nseg > 0 && ph.vaddr < PGROUNDUP(end))
      return -1;
    if (ph.vaddr + ph.memsz > ASLR_IMAGE_MAXSIZE)
      return -1;
    if (nseg == 0)
      low = ph.vaddr;
    end = ph.vaddr + ph.memsz;
    segs[nseg].vaddr = ph.vaddr;
    segs[nseg].memsz = ph.memsz;
    segs[nseg].off = ph.off;
    segs[nseg].filesz = ph.filesz;
    segs[nseg].writable = (ph.flags & ELF_PROG_FLAG_WRITE) != 0;
    nseg++;
  }
  if (nseg == 0)
    return -1;

  // Where will the image go? An ET_DYN file may be linked at any address;
  // "bias" is how far we move it from there.
  if (elf->type == ELF_ET_DYN) {
    uint64 base = (ASLR_IMAGE_LO + aslr_pick(ASLR_IMAGE)) * PGSIZE;
    bias = base - low;
  } else if (have_dyn) {
    return -1; // fixed addresses and relocations do not go together
  }

  // Pass 2: allocate the pages and copy the contents.
  *top = 0;
  for (i = 0, off = elf->phoff; i < elf->phnum; i++, off += sizeof(ph)) {
    if (readi(ip, 0, (uint64)&ph, off, sizeof(ph)) != sizeof(ph))
      return -1;
    if (ph.type != ELF_PROG_LOAD || ph.memsz == 0)
      continue;
    uint64 va = bias + ph.vaddr;
    uint64 e = uvmalloc(pagetable, va, va + ph.memsz, flags2perm(ph.flags));
    if (e == 0)
      return -1;
    *top = PGROUNDUP(e);
    if (loadseg(pagetable, va, ip, ph.off, ph.filesz) < 0)
      return -1;
  }

  if (elf->entry < low || elf->entry >= end)
    return -1;
  if (have_dyn &&
      apply_relocs(pagetable, ip, segs, nseg, bias, dyn_off, dyn_size) < 0)
    return -1;

  *entry = bias + elf->entry;
  return 0;
}

//
// the implementation of the exec() system call
//
int
kexec(char *path, char **argv)
{
  char *s, *last;
  uint64 argc, sp, ustack[MAXARG], stackbase;
  struct elfhdr elf;
  struct inode *ip;
  pagetable_t pagetable = 0, oldpagetable;
  struct proc *p = myproc();
  uint64 entry, imgtop;

  begin_op();

  // Open the executable file.
  if ((ip = namei(path)) == 0) {
    end_op();
    return -1;
  }
  ilock(ip);

  // Read the ELF header.
  if (readi(ip, 0, (uint64)&elf, 0, sizeof(elf)) != sizeof(elf))
    goto bad;

  // Is this really an ELF file?
  if (elf.magic != ELF_MAGIC)
    goto bad;

  // The new address space is built next to the old one. The old one
  // stays in p->pagetable until the very end, so a failed exec() leaves
  // the calling process intact.
  if ((pagetable = proc_pagetable(p)) == 0)
    goto bad;

  // Load program into memory (at a random place if it can be moved).
  if (load_image(pagetable, ip, &elf, &entry, &imgtop) < 0)
    goto bad;
  iunlockput(ip);
  end_op();
  ip = 0;

  // Choose where the stack and the heap go. Each window lies above the
  // previous one, so the three regions can not overlap.
  //
  // stack: one guard page, USERSTACK pages of stack, the top is "stack_top".
  // heap:  its first page is mapped now, sbrk() grows it from there.
  uint64 stack_top =
    (ASLR_STACK_LO + USERSTACK + 1 + aslr_pick(ASLR_STACK)) * PGSIZE;
  uint64 guard = stack_top - (USERSTACK + 1) * PGSIZE;
  uint64 heap = (ASLR_HEAP_LO + aslr_pick(ASLR_HEAP)) * PGSIZE;
  if (imgtop > guard) // an image of fixed addresses may be too big
    goto bad;

  // Make the first page inaccessible as a stack guard,
  // use the rest as the user stack.
  if (uvmalloc(pagetable, guard, stack_top, PTE_W) == 0)
    goto bad;
  uvmclear(pagetable, guard);
  sp = stack_top;
  stackbase = sp - USERSTACK * PGSIZE;

  // First page of the heap.
  if (uvmalloc(pagetable, heap, heap + PGSIZE, PTE_W) == 0)
    goto bad;

  // Copy argument strings into new stack, remember their
  // addresses in ustack[].
  for (argc = 0; argv[argc]; argc++) {
    sp -= strlen(argv[argc]) + 1;
    sp -= sp % 16; // riscv sp must be 16-byte aligned
    if (sp < stackbase)
      goto bad;
    if (copyout(pagetable, stack_top, sp, argv[argc], strlen(argv[argc]) + 1) <
        0)
      goto bad;
    ustack[argc] = sp;
  }
  ustack[argc] = 0;

  // push a copy of ustack[], the array of argv[] pointers.
  sp -= (argc + 1) * sizeof(uint64);
  sp -= sp % 16;
  if (sp < stackbase)
    goto bad;
  if (copyout(pagetable, stack_top, sp, (char *)ustack,
              (argc + 1) * sizeof(uint64)) < 0)
    goto bad;

  // a0 and a1 contain arguments to user main(argc, argv)
  // argc is returned via the system call return
  // value, which goes in a0.
  p->trapframe->a1 = sp;

  // Save program name for debugging.
  for (last = s = path; *s; s++)
    if (*s == '/')
      last = s + 1;
  safestrcpy(p->name, last, sizeof(p->name));

  // Commit to the user image. Nothing below can fail.
  oldpagetable = p->pagetable;
  p->pagetable = pagetable;
  p->heap_base = heap + PGSIZE; // the break starts after the first page
  p->sz = p->heap_base;
  p->trapframe->epc = entry; // initial program counter = ulib.c:start()
  p->trapframe->sp = sp;     // initial stack pointer
  proc_freepagetable(oldpagetable);

  return argc; // this ends up in a0, the first argument to main(argc, argv)

bad:
  if (pagetable)
    proc_freepagetable(pagetable);
  if (ip) {
    iunlockput(ip);
    end_op();
  }
  return -1;
}

// Load an ELF program segment into pagetable at virtual address va.
// va must be page-aligned
// and the pages from va to va+sz must already be mapped.
// Returns 0 on success, -1 on failure.
static int
loadseg(pagetable_t pagetable, uint64 va, struct inode *ip, uint offset,
        uint sz)
{
  uint i, n;
  uint64 pa;

  for (i = 0; i < sz; i += PGSIZE) {
    pa = walkaddr(pagetable, va + i);
    if (pa == 0)
      panic("loadseg: address should exist");
    if (sz - i < PGSIZE)
      n = sz - i;
    else
      n = PGSIZE;
    if (readi(ip, 0, (uint64)pa, offset + i, n) != n)
      return -1;
  }

  return 0;
}
