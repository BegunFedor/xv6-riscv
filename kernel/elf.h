// Format of an ELF executable file

#define ELF_MAGIC 0x464C457FU // "\x7FELF" in little endian

// File header
struct elfhdr {
  uint magic; // must equal ELF_MAGIC
  uchar elf[12];
  ushort type;
  ushort machine;
  uint version;
  uint64 entry;
  uint64 phoff;
  uint64 shoff;
  uint flags;
  ushort ehsize;
  ushort phentsize;
  ushort phnum;
  ushort shentsize;
  ushort shnum;
  ushort shstrndx;
};

// Program section header
struct proghdr {
  uint32 type;
  uint32 flags;
  uint64 off;
  uint64 vaddr;
  uint64 paddr;
  uint64 filesz;
  uint64 memsz;
  uint64 align;
};

// Values for Proghdr type
#define ELF_PROG_LOAD 1

// Flag bits for Proghdr flags
#define ELF_PROG_FLAG_EXEC  1
#define ELF_PROG_FLAG_WRITE 2
#define ELF_PROG_FLAG_READ  4

// File types (elfhdr.type)
#define ELF_ET_EXEC 2 // fixed addresses
#define ELF_ET_DYN  3 // position independent: may be loaded anywhere

// Machine and format checks (elfhdr.machine, elfhdr.elf[])
#define ELF_EM_RISCV   243
#define ELF_CLASS64    2
#define ELF_LITTLE_END 1

// More program header types
#define ELF_PROG_DYNAMIC 2

// One entry of the dynamic section (PT_DYNAMIC points to an array of them)
struct elfdyn {
  long tag;
  uint64 val;
};

// Tags of the dynamic section that the loader looks at
#define ELF_DT_NULL     0
#define ELF_DT_NEEDED   1  // needs a shared library: not supported
#define ELF_DT_PLTRELSZ 2  // PLT relocations: not supported
#define ELF_DT_RELA     7  // address of the relocation table
#define ELF_DT_RELASZ   8  // its size in bytes
#define ELF_DT_RELAENT  9  // size of one entry
#define ELF_DT_INIT     12 // initialization functions: not supported
#define ELF_DT_FINI     13
#define ELF_DT_REL      17 // relocations without addend: not supported
#define ELF_DT_TEXTREL  22 // relocations in the code: not supported
#define ELF_DT_JMPREL   23 // PLT relocations: not supported

// One relocation with an explicit addend
struct elfrela {
  uint64 offset; // where to write (relative to the load address)
  uint64 info;   // (symbol << 32) | type
  long addend;
};

#define ELF_R_RISCV_RELATIVE 3 // *(base + offset) = base + addend
