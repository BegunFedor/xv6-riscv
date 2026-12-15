// aslrtest: checks of the address space layout randomization.
//
// Most tests start the helper programs (aslrprobe, fixedprobe, echo)
// through fork+exec, read what they print and compare the addresses:
//   modes        the aslrctl() system call
//   placement    controlled modes 0..5 move exactly the region they should
//   random       random mode: positions vary, stay in their windows, keep
//                the internal layout of the image, relocations work
//   seed         the same seed gives the same sequence
//   fixed        a program with fixed addresses (ET_EXEC) keeps its image
//   argv         arguments reach main() on the moved stack
//   fork         the child gets its own copy of image, heap and stack
//   lazy         lazily grown heap, and holes between the regions fault
//   guard        the page below the stack faults
//   shrink       sbrk() cannot shrink the heap below its start
//   badelf       damaged ELF files are rejected and the caller survives
//   rollback     failed exec() calls give back all their memory
//
// Prints "ASLR PASS" at the end if everything is fine.

#include "kernel/param.h"
#include "kernel/types.h"
#include "kernel/elf.h"
#include "kernel/fcntl.h"
#include "kernel/aslr.h"
#include "kernel/riscv.h"
#include "user/user.h"

#define NSAMPLE 64

static int failures;

static void
check(int cond, char *what)
{
  if (!cond) {
    printf("FAIL: %s\n", what);
    failures++;
  }
}

// ---- helpers --------------------------------------------------------------

struct sample {
  uint64 code, data, end, local, brk, heap;
  uint64 flag; // reloc= (aslrprobe) or ok= (fixedprobe)
  int valid;   // 1 if the line was complete
};

// Find "key=" in buf and read the hex number after it.
static int
field(char *buf, char *key, uint64 *out)
{
  int kl = strlen(key);

  for (char *p = buf; *p; p++) {
    if (memcmp(p, key, kl) != 0)
      continue;
    char *q = p + kl;
    if (q[0] == '0' && q[1] == 'x')
      q += 2;
    uint64 v = 0;
    int digits = 0;
    for (;; q++, digits++) {
      int c = *q, d;
      if (c >= '0' && c <= '9')
        d = c - '0';
      else if (c >= 'a' && c <= 'f')
        d = c - 'a' + 10;
      else if (c >= 'A' && c <= 'F')
        d = c - 'A' + 10;
      else
        break;
      v = v * 16 + d;
    }
    if (digits == 0)
      return 0;
    *out = v;
    return 1;
  }
  return 0;
}

// Run path with args, collect its standard output in buf (at most n-1
// bytes), return the exit status of the child in *status.
static int
capture(char *path, char **args, char *buf, int n, int *status)
{
  int fds[2], len = 0, r;

  if (pipe(fds) < 0)
    return -1;
  int pid = fork();
  if (pid < 0)
    return -1;
  if (pid == 0) {
    close(1);
    dup(fds[1]);
    close(fds[0]);
    close(fds[1]);
    exec(path, args);
    exit(99);
  }
  close(fds[1]);
  while (len < n - 1 && (r = read(fds[0], buf + len, n - 1 - len)) > 0)
    len += r;
  buf[len] = 0;
  close(fds[0]);
  wait(status);
  return len;
}

// Start aslrprobe (kind 0) or fixedprobe (kind 1) and parse its line.
static void
get_sample(int kind, struct sample *s)
{
  char buf[256];
  int status;
  char *args[] = {kind ? "fixedprobe" : "aslrprobe", 0};

  memset(s, 0, sizeof(*s));
  capture(args[0], args, buf, sizeof(buf), &status);
  s->valid = field(buf, "code=", &s->code) && field(buf, "data=", &s->data) &&
             field(buf, "end=", &s->end) && field(buf, "local=", &s->local) &&
             field(buf, "brk=", &s->brk);
  if (kind == 0)
    s->valid = s->valid && field(buf, "heap=", &s->heap) &&
               field(buf, "reloc=", &s->flag);
  else
    s->valid = s->valid && field(buf, "ok=", &s->flag);
  if (!s->valid || status != 0)
    s->valid = 0;
}

// Number of different values among a[0..n).
static int
distinct(uint64 *a, int n)
{
  int count = 0;

  for (int i = 0; i < n; i++) {
    int seen = 0;
    for (int j = 0; j < i; j++)
      if (a[j] == a[i])
        seen = 1;
    if (!seen)
      count++;
  }
  return count;
}

static void
report(char *name, int failures_before)
{
  if (failures == failures_before)
    printf("ok %s\n", name);
}

// Run a child that must be killed by the kernel (invalid memory access).
// Returns 1 if the kernel killed it.
static int
killed_by_kernel(volatile char *addr, int write)
{
  int status;
  int pid = fork();

  if (pid < 0)
    return 0;
  if (pid == 0) {
    if (write)
      *addr = 1;
    else
      (void)*addr;
    exit(0); // the access did not fault
  }
  wait(&status);
  return status == -1;
}

// Free physical pages, counted with sbrk (like usertests does).
static int
countfree(void)
{
  int n = 0;
  uint64 sz0 = (uint64)sbrk(0);

  while (sbrk(PGSIZE) != SBRK_ERROR)
    n++;
  sbrk(-((uint64)sbrk(0) - sz0));
  return n;
}

// ---- tests ----------------------------------------------------------------

static void
test_modes(void)
{
  int f = failures;

  check(aslrctl(6, 0) == -1, "modes: mode 6 must be rejected");
  for (int m = 0; m <= 5; m++)
    check(aslrctl(m, 0) == m, "modes: setting a mode returns it");
  check(aslrctl(-1, ~0UL) == 5, "modes: query returns the current mode");
  aslrctl(1, 0);
  report("modes", f);
}

// Controlled modes: compare with mode 0, where every region sits at the
// lowest position.
static void
test_placement(void)
{
  int f = failures;
  struct sample base = {0}, s = {0};
  uint64 maxi = (1UL << ASLR_IMAGE_BITS) - 1;
  uint64 maxs = (1UL << ASLR_STACK_BITS) - 1;
  uint64 maxh = (1UL << ASLR_HEAP_BITS) - 1;

  aslrctl(0, 0);
  get_sample(0, &base);
  check(base.valid && base.flag == 1, "placement: mode 0 sample");
  // The lowest positions are known exactly.
  check(base.brk == (ASLR_HEAP_LO + 1) * PGSIZE,
        "placement: mode 0 heap at the start of its window");
  check(base.local / PGSIZE == ASLR_STACK_LO + USERSTACK,
        "placement: mode 0 stack at the start of its window");
  check(base.code >= ASLR_IMAGE_LO * PGSIZE &&
          base.code < (ASLR_IMAGE_LO + 64) * PGSIZE,
        "placement: mode 0 image at the start of its window");
  // The same sample again: mode 0 is deterministic.
  for (int i = 0; i < 3; i++) {
    get_sample(0, &s);
    check(s.valid && s.code == base.code && s.local == base.local &&
            s.brk == base.brk && s.heap == base.heap,
          "placement: mode 0 repeats");
  }

  // mode -> how far each region must move (in pages)
  static const struct {
    int mode;
    char *name;
    uint64 dcode, dlocal, dbrk;
  } expect[] = {
    {2, "all", 0, 0, 0}, // filled in below
    {3, "image", 0, 0, 0},
    {4, "stack", 0, 0, 0},
    {5, "heap", 0, 0, 0},
  };
  for (int i = 0; i < 4; i++) {
    int mode = expect[i].mode;
    uint64 dcode = 0, dlocal = 0, dbrk = 0;

    if (mode == 2 || mode == 3)
      dcode = maxi * PGSIZE;
    if (mode == 2 || mode == 4)
      dlocal = maxs * PGSIZE;
    if (mode == 2 || mode == 5)
      dbrk = maxh * PGSIZE;

    aslrctl(mode, 0);
    get_sample(0, &s);
    check(s.valid && s.flag == 1, "placement: sample is valid");
    check(s.code - base.code == dcode, "placement: image shift");
    check(s.local - base.local == dlocal, "placement: stack shift");
    check(s.brk - base.brk == dbrk, "placement: heap shift");
    // Untouched regions keep their addresses; the image keeps its shape.
    check(s.data - s.code == base.data - base.code,
          "placement: data-code distance");
    check(s.end - s.code == base.end - base.code,
          "placement: end-code distance");
    check(s.heap - s.brk == base.heap - base.brk,
          "placement: heap object stays inside the heap");
  }
  aslrctl(1, 0);
  report("placement", f);
}

static void
test_random(void)
{
  int f = failures;
  struct sample s = {0}, first = {0};
  uint64 code[NSAMPLE] = {0}, stack[NSAMPLE] = {0}, heap[NSAMPLE] = {0};

  aslrctl(1, 0);
  for (int i = 0; i < NSAMPLE; i++) {
    get_sample(0, &s);
    check(s.valid, "random: sample is valid");
    check(s.flag == 1, "random: relocations were applied");
    if (i == 0)
      first = s;
    code[i] = s.code / PGSIZE;
    stack[i] = s.local / PGSIZE;
    heap[i] = s.brk / PGSIZE;
    // internal layout of the image does not change
    check(s.data - s.code == first.data - first.code,
          "random: data-code distance");
    check(s.end - s.code == first.end - first.code,
          "random: end-code distance");
    check(s.heap - s.brk == first.heap - first.brk, "random: heap object");
    // each region stays in its own window ...
    check(s.code >= ASLR_IMAGE_LO * PGSIZE &&
            s.end < (ASLR_IMAGE_LO + (1 << ASLR_IMAGE_BITS) + 256) * PGSIZE,
          "random: image window");
    check(s.local / PGSIZE >= ASLR_STACK_LO + USERSTACK &&
            s.local / PGSIZE <
              ASLR_STACK_LO + USERSTACK + 1 + (1 << ASLR_STACK_BITS),
          "random: stack window");
    check(s.brk / PGSIZE > ASLR_HEAP_LO &&
            s.brk / PGSIZE <= ASLR_HEAP_LO + (1 << ASLR_HEAP_BITS),
          "random: heap window");
    // ... so they stay in the usual order
    check(s.end < s.local && s.local < s.brk && s.brk < s.heap,
          "random: order image < stack < heap");
  }
  // With 64 draws from 4096 / 8192 positions, about 63 different values
  // are expected; fewer than 52 would mean the generator is broken.
  int dc = distinct(code, NSAMPLE), ds = distinct(stack, NSAMPLE),
      dh = distinct(heap, NSAMPLE);
  printf("random: distinct values of %d: image %d, stack %d, heap %d\n",
         NSAMPLE, dc, ds, dh);
  check(dc >= 52, "random: image position varies");
  check(ds >= 52, "random: stack position varies");
  check(dh >= 52, "random: heap position varies");
  report("random", f);
}

static void
test_seed(void)
{
  int f = failures;
  struct sample a[8] = {{0}}, b[8] = {{0}}, c[8] = {{0}};

  aslrctl(1, 12345);
  for (int i = 0; i < 8; i++)
    get_sample(0, &a[i]);
  aslrctl(1, 12345);
  for (int i = 0; i < 8; i++)
    get_sample(0, &b[i]);
  aslrctl(1, 54321);
  for (int i = 0; i < 8; i++)
    get_sample(0, &c[i]);

  int same = 1, differs = 0;
  for (int i = 0; i < 8; i++) {
    check(a[i].valid && b[i].valid && c[i].valid, "seed: samples are valid");
    if (a[i].code != b[i].code || a[i].local != b[i].local ||
        a[i].brk != b[i].brk)
      same = 0;
    if (a[i].code != c[i].code || a[i].local != c[i].local ||
        a[i].brk != c[i].brk)
      differs = 1;
  }
  check(same, "seed: the same seed repeats the sequence");
  check(differs, "seed: another seed gives another sequence");
  aslrctl(1, 0);
  report("seed", f);
}

static void
test_fixed(void)
{
  int f = failures;
  struct sample s = {0}, first = {0};
  uint64 stack[16] = {0}, heap[16] = {0};

  aslrctl(1, 0);
  for (int i = 0; i < 16; i++) {
    get_sample(1, &s);
    check(s.valid && s.flag == 1, "fixed: program runs correctly");
    if (i == 0)
      first = s;
    check(s.code >= 0x10000 && s.code < 0x11000,
          "fixed: code stays at 0x10000");
    check(s.code == first.code && s.data == first.data && s.end == first.end,
          "fixed: image keeps its addresses");
    stack[i] = s.local / PGSIZE;
    heap[i] = s.brk / PGSIZE;
  }
  check(distinct(stack, 16) >= 8, "fixed: stack still moves");
  check(distinct(heap, 16) >= 8, "fixed: heap still moves");
  report("fixed", f);
}

static void
test_argv(void)
{
  int f = failures;
  char buf[64];
  int status;
  char *args[] = {"echo", "a", "bb", "ccc", 0};

  aslrctl(1, 0);
  capture("echo", args, buf, sizeof(buf), &status);
  check(status == 0 && strcmp(buf, "a bb ccc\n") == 0,
        "argv: arguments arrive in order");
  report("argv", f);
}

static void
test_fork(void)
{
  int f = failures;
  int status;
  char *p = sbrk(3 * PGSIZE);
  char *top = sbrk(0);
  int local = 1234;

  check(p != SBRK_ERROR, "fork: sbrk");
  strcpy(p, "parent");
  p[2 * PGSIZE] = 'x';
  int pid = fork();
  if (pid == 0) {
    if (strcmp(p, "parent") != 0 || p[2 * PGSIZE] != 'x')
      exit(1); // heap not copied
    if (sbrk(0) != top)
      exit(2); // break not inherited
    if (local != 1234)
      exit(3); // stack not copied
    strcpy(p, "child");
    local = 99;
    exit(0);
  }
  wait(&status);
  check(status == 0, "fork: child sees heap, break and stack of the parent");
  check(strcmp(p, "parent") == 0 && local == 1234,
        "fork: child writes do not reach the parent");
  sbrk(-3 * PGSIZE);
  report("fork", f);
}

static void
test_lazy(void)
{
  int f = failures;
  char *old = sbrklazy(10 * PGSIZE);

  check(old != SBRK_ERROR, "lazy: sbrklazy");
  old[5 * PGSIZE + 1] = 7; // first touch allocates the page
  old[9 * PGSIZE + 100] = 8;
  check(old[5 * PGSIZE + 1] == 7 && old[9 * PGSIZE + 100] == 8 &&
          old[3 * PGSIZE] == 0,
        "lazy: pages appear zeroed and keep what is written");
  sbrk(-10 * PGSIZE);

  // Holes must fault: the null pointer, the gap between image and stack,
  // and the area above the break.
  check(killed_by_kernel((char *)0, 0), "lazy: address 0 is not mapped");
  check(killed_by_kernel((char *)(20 * 1024 * 1024), 1),
        "lazy: hole between image and stack");
  check(killed_by_kernel(sbrk(0) + 10 * PGSIZE, 1),
        "lazy: memory above the break");
  report("lazy", f);
}

static void
test_guard(void)
{
  int f = failures;
  int status;
  int pid = fork();

  if (pid == 0) {
    volatile char *sp = (char *)r_sp();
    sp -= USERSTACK * PGSIZE; // the guard page
    (void)*sp;
    exit(0);
  }
  wait(&status);
  check(status == -1, "guard: page below the stack faults");
  report("guard", f);
}

static void
test_shrink(char *heap0)
{
  int f = failures;
  char *b = sbrk(0);

  check(b >= heap0, "shrink: break never below its start");
  sbrk(2 * PGSIZE);
  check(sbrk(-2 * PGSIZE) == b + 2 * PGSIZE && sbrk(0) == b,
        "shrink: grow and shrink back");
  // down to the start of the heap is allowed, one byte lower is not
  char *cur = sbrk(0);
  int below = (int)(cur - heap0) + 1;
  check(sbrk(-below) == SBRK_ERROR, "shrink: below the heap start is refused");
  check(sbrk(0) == cur, "shrink: a refused request changes nothing");
  check(sbrk(-(int)(cur - heap0)) == cur && sbrk(0) == heap0,
        "shrink: down to the heap start is allowed");
  report("shrink", f);
}

// Write len bytes to name.
static void
writefile(char *name, char *buf, int len)
{
  int fd = open(name, O_CREATE | O_WRONLY | O_TRUNC);

  if (fd < 0) {
    printf("FAIL: cannot create %s\n", name);
    failures++;
    return;
  }
  for (int off = 0; off < len;) {
    int n = len - off > 512 ? 512 : len - off;
    if (write(fd, buf + off, n) != n) {
      printf("FAIL: cannot write %s\n", name);
      failures++;
      break;
    }
    off += n;
  }
  close(fd);
}

// exec must fail: run it in a child, which exits with 3 if exec returned.
static int
exec_fails(char *path, char **args)
{
  int status;
  int pid = fork();

  if (pid == 0) {
    close(1); // do not clutter the output if it succeeds
    exec(path, args);
    exit(3);
  }
  wait(&status);
  return status == 3;
}

static char elf[64 * 1024];

static void
test_badelf(void)
{
  int f = failures;
  int fd = open("aslrprobe", O_RDONLY);
  int len = 0, r;
  char *args[] = {"bad.elf", 0};

  check(fd >= 0, "badelf: cannot open aslrprobe");
  while ((r = read(fd, elf + len, sizeof(elf) - len)) > 0)
    len += r;
  close(fd);
  check(len > 1000 && len < (int)sizeof(elf), "badelf: size of aslrprobe");

  struct elfhdr *eh = (struct elfhdr *)elf;
  struct proghdr *ph = (struct proghdr *)(elf + eh->phoff);
  struct proghdr *dynph = 0, *loadph = 0;

  check(eh->type == ELF_ET_DYN,
        "badelf: aslrprobe must be position independent");
  for (int i = 0; i < eh->phnum; i++) {
    if (ph[i].type == ELF_PROG_DYNAMIC)
      dynph = &ph[i];
  }
  check(dynph != 0, "badelf: aslrprobe has a dynamic section");
  if (dynph == 0 || failures != f)
    return;

  // Find the relocation table in the file.
  struct elfdyn *dyn = (struct elfdyn *)(elf + dynph->off);
  struct elfdyn *dynrela = 0;
  for (struct elfdyn *d = dyn; d->tag != ELF_DT_NULL; d++)
    if (d->tag == ELF_DT_RELA)
      dynrela = d;
  check(dynrela != 0, "badelf: relocation table present");
  if (dynrela == 0)
    return;
  for (int i = 0; i < eh->phnum; i++)
    if (ph[i].type == ELF_PROG_LOAD && ph[i].vaddr <= dynrela->val &&
        dynrela->val < ph[i].vaddr + ph[i].filesz)
      loadph = &ph[i];
  check(loadph != 0, "badelf: table lies in a segment");
  if (loadph == 0)
    return;
  struct elfrela *rela =
    (struct elfrela *)(elf + loadph->off + (dynrela->val - loadph->vaddr));

  // The undamaged file must work (it is the same as aslrprobe).
  {
    char buf[256];
    int status;
    writefile("bad.elf", elf, len);
    capture("bad.elf", args, buf, sizeof(buf), &status);
    check(status == 0 && strlen(buf) > 10, "badelf: a copy of the file runs");
  }

  uint64 save_off = rela[0].offset, save_info = rela[0].info;
  uint16 save_type = eh->type, save_mach = eh->machine, save_phnum = eh->phnum;
  uint64 save_entry = eh->entry;
  long save_tag = dyn[0].tag;
  uchar save_class = elf[4];

  eh->type = 1;
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: wrong file type");
  eh->type = save_type;

  eh->machine = 62;
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: wrong machine");
  eh->machine = save_mach;

  elf[4] = 1; // 32-bit
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: wrong class");
  elf[4] = save_class;

  eh->phnum = 0;
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: no program headers");
  eh->phnum = save_phnum;

  eh->entry = 0x7fffffff;
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: entry outside the image");
  eh->entry = save_entry;

  writefile("bad.elf", elf, 100);
  check(exec_fails("bad.elf", args), "badelf: truncated file");

  rela[0].info = (save_info & ~0xffffffffUL) | 2; // R_RISCV_64: needs symbols
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: unsupported relocation type");

  rela[0].info = save_info | (1UL << 32); // refers to a symbol
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: relocation with a symbol");
  rela[0].info = save_info;

  rela[0].offset = 0; // a write into the code
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: relocation target in the code");

  rela[0].offset = ~0UL - 3; // far outside the image, must not overflow
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: relocation target huge");

  rela[0].offset = save_off + 1; // not aligned
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: relocation target unaligned");
  rela[0].offset = save_off;

  dyn[0].tag = ELF_DT_NEEDED; // wants a shared library
  writefile("bad.elf", elf, len);
  check(exec_fails("bad.elf", args), "badelf: needs a shared library");
  dyn[0].tag = save_tag;

  unlink("bad.elf");
  report("badelf", f);
}

static char big[2][PGSIZE];

static void
test_rollback(void)
{
  int f = failures;
  int before = countfree();

  memset(big[0], 'x', PGSIZE - 1);
  memset(big[1], 'y', PGSIZE - 1);
  char *args[] = {"echo", big[0], big[1], 0};
  char *notelf[] = {"README", 0};

  // The arguments do not fit on the one page of stack: exec fails after the
  // image, the stack and the heap were already built.
  for (int i = 0; i < 16; i++) {
    check(exec_fails("echo", args), "rollback: too many arguments");
    check(exec_fails("README", notelf), "rollback: not an ELF file");
  }
  int after = countfree();
  printf("rollback: free pages before %d, after %d\n", before, after);
  check(before == after, "rollback: failed exec() gives all pages back");

  // The caller itself must survive a failed exec().
  int pid = fork();
  if (pid == 0) {
    int stackvar = 77;
    char *hp = sbrk(PGSIZE);
    hp[0] = 5;
    if (exec("echo", args) != -1)
      exit(1);
    exit(stackvar == 77 && hp[0] == 5 ? 0 : 2);
  }
  int status;
  wait(&status);
  check(status == 0, "rollback: the old image works after a failed exec()");
  report("rollback", f);
}

int
main(int argc, char **argv)
{
  char *heap0 = sbrk(0); // start of the heap, before anything grows it

  test_modes();
  test_placement();
  test_random();
  test_seed();
  test_fixed();
  test_argv();
  test_fork();
  test_lazy();
  test_guard();
  test_shrink(heap0);
  test_badelf();
  test_rollback();

  aslrctl(1, 0);
  if (failures == 0) {
    printf("ASLR PASS\n");
    exit(0);
  }
  printf("ASLR FAIL: %d checks failed\n", failures);
  exit(1);
}
