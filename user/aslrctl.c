// aslrctl [mode [seed]]: choose how exec() places new programs.
//   mode 0  off: every region at the lowest position of its window
//   mode 1  random (default)
//   mode 2  every region at the highest position
//   mode 3  only the image at the highest position
//   mode 4  only the stack at the highest position
//   mode 5  only the heap at the highest position
//   seed    a non-zero number makes the random sequence reproducible;
//           without it (or with 0) the timer is mixed in
// Without arguments only prints the current mode.

#include "kernel/types.h"
#include "user/user.h"

int
main(int argc, char **argv)
{
  int mode = -1;
  uint64 seed = ~0UL; // "keep the seed"

  if (argc > 1) {
    mode = atoi(argv[1]);
    seed = 0; // a mode without a seed: unpredictable again
  }
  if (argc > 2)
    seed = atoi(argv[2]);
  int r = aslrctl(mode, seed);
  if (r < 0) {
    fprintf(2, "usage: aslrctl [mode 0..5 [seed]]\n");
    exit(1);
  }
  printf("aslr mode = %d\n", r);
  exit(0);
}
