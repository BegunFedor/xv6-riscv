// Address space layout randomization (ASLR) for user processes.
//
// exec() picks three independent random positions, one for each region:
//
//   image  -- code and data of the program (only if it is position
//             independent, ELF type ET_DYN)
//   stack  -- guard page and the user stack
//   heap   -- start of the area grown by sbrk()
//
// The regions keep their classic order in memory (image, stack, heap,
// with the heap growing up to TRAPFRAME), but each one is moved inside
// its own window. The windows never overlap, so the regions cannot
// collide. All addresses are below 100 MiB because the usertests of
// this repository assume that sbrk() can reach the 100 MiB mark.
//
//   address (pages of 4 KiB)
//   0x00100 ..  image window  (12 bits: 4096 positions, up to 17 MiB)
//   0x01800 ..  stack window  (13 bits: 8192 positions, 24 .. 57 MiB)
//   0x03840 ..  heap window   (13 bits: 8192 positions, 56 .. 88 MiB)

// Indexes of the regions (used by aslr_pick and by the mode table).
#define ASLR_IMAGE 0
#define ASLR_STACK 1
#define ASLR_HEAP  2

// Where a window starts, in pages.
#define ASLR_IMAGE_LO 256
#define ASLR_STACK_LO 6144
#define ASLR_HEAP_LO  14400

// How many random bits each window has.
#define ASLR_IMAGE_BITS 12
#define ASLR_STACK_BITS 13
#define ASLR_HEAP_BITS  13

// A position-independent image must end below this address, otherwise it
// could run into the stack window (2^12 + 256 pages of the largest base,
// plus 6 MiB for the image itself, stay below ASLR_STACK_LO).
#define ASLR_IMAGE_MAXSIZE (6 * 1024 * 1024)

// Modes of the generator, set with the aslrctl() system call.
//   0  off: every region sits at the lowest position of its window
//   1  random: every region is chosen at random (the default)
//   2  every region at the highest position
//   3  only the image at the highest position, others at the lowest
//   4  only the stack at the highest position, others at the lowest
//   5  only the heap at the highest position, others at the lowest
#define ASLR_MODE_OFF    0
#define ASLR_MODE_RANDOM 1
#define ASLR_MODE_MAX    5

// Value of the seed argument of aslrctl() that means "do not touch the seed".
#define ASLR_KEEP_SEED (~0UL)
