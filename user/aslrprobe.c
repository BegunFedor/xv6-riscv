// aslrprobe: shows where exec() put this program.
//
//   aslrprobe      prints one line "SAMPLE code=... data=... ..." and exits
//   aslrprobe N    runs "aslrprobe" N times, each time through fork+exec,
//                  so that every line comes from a freshly loaded process
//
// The fields of a SAMPLE line:
//   code   address of a function            (where the image is)
//   data   address of an initialized global (the image, writable part)
//   end    first address after the image    (linker symbol "end")
//   local  address of a local variable      (where the stack is)
//   brk    end of the heap at program start (sbrk(0), before malloc)
//   heap   address returned by malloc       (inside the heap)
//   reloc  1 if the pointers stored in the data were fixed correctly
//
// The program uses no system call that is new, so it also builds and runs
// on the original xv6: the same measurement is taken there as a baseline.

#include "kernel/types.h"
#include "user/user.h"

extern char end[];

int marker = 42;
int marker2 = 7;

static int
twice(int x)
{
  return 2 * x;
}

// These globals hold addresses. When the image is moved, the loader must
// fix each of them (R_RISCV_RELATIVE relocations); "volatile" stops the
// compiler from replacing them with constants.
static int *volatile marker_ptr = &marker;
static int (*volatile fn_ptr)(int) = twice;
static int *volatile ptr_table[] = {&marker, &marker2};
static const char *volatile names[] = {"alpha", "beta", "gamma"};

static int
reloc_ok(void)
{
  if (*marker_ptr != 42 || marker_ptr != &marker)
    return 0;
  if (fn_ptr(21) != 42 || fn_ptr != twice)
    return 0;
  if (*ptr_table[0] != 42 || *ptr_table[1] != 7 || ptr_table[1] != &marker2)
    return 0;
  if (strcmp(names[1], "beta") != 0 || strcmp(names[2], "gamma") != 0)
    return 0;
  return 1;
}

int
main(int argc, char **argv)
{
  if (argc > 1) {
    int n = atoi(argv[1]);
    for (int i = 0; i < n; i++) {
      int pid = fork();
      if (pid < 0) {
        fprintf(2, "aslrprobe: fork failed\n");
        exit(1);
      }
      if (pid == 0) {
        char *args[] = {"aslrprobe", 0};
        exec("aslrprobe", args);
        fprintf(2, "aslrprobe: exec failed\n");
        exit(1);
      }
      wait(0);
    }
    exit(0);
  }

  int local = 0;
  char *brk0 = sbrk(0); // the heap start, before malloc grows it
  char *heap = malloc(16);

  printf("SAMPLE code=%p data=%p end=%p local=%p brk=%p heap=%p reloc=%d\n",
         (void *)twice, (void *)&marker, (void *)end, (void *)&local,
         (void *)brk0, (void *)heap, reloc_ok());
  exit(0);
}
