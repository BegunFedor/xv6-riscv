// fixedprobe: a program linked at fixed addresses (ELF type ET_EXEC).
// It is linked at 0x10000 (user/fixed.ld). exec() must keep its image
// where the file says, and still move its stack and its heap.

#include "kernel/types.h"
#include "user/user.h"

extern char end[];

int marker = 42;
int zeros[64]; // must be zero after loading (BSS)

static int
twice(int x)
{
  return 2 * x;
}

static int *volatile marker_ptr = &marker;
static int (*volatile fn_ptr)(int) = twice;

int
main(int argc, char **argv)
{
  int local = 0;
  int ok = *marker_ptr == 42 && fn_ptr(21) == 42;

  for (int i = 0; i < 64; i++)
    if (zeros[i] != 0)
      ok = 0;
  printf("FIXED code=%p data=%p end=%p local=%p brk=%p ok=%d\n", (void *)twice,
         (void *)&marker, (void *)end, (void *)&local, (void *)sbrk(0), ok);
  exit(0);
}
