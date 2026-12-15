// Position generator for ASLR. See aslr.h for the layout.

#include "types.h"
#include "param.h"
#include "memlayout.h"
#include "riscv.h"
#include "spinlock.h"
#include "proc.h"
#include "defs.h"
#include "aslr.h"

// Number of random bits of each window, indexed by ASLR_IMAGE/STACK/HEAP.
static const int window_bits[3] = {
  ASLR_IMAGE_BITS,
  ASLR_STACK_BITS,
  ASLR_HEAP_BITS,
};

// For each mode, the set of regions that sit at the highest position
// (bit i is set for region i). Used only by the controlled modes.
static const int highest[ASLR_MODE_MAX + 1] = {
  0,                                                        // 0: none
  0,                                                        // 1: random, unused
  (1 << ASLR_IMAGE) | (1 << ASLR_STACK) | (1 << ASLR_HEAP), // 2: all
  1 << ASLR_IMAGE,                                          // 3
  1 << ASLR_STACK,                                          // 4
  1 << ASLR_HEAP,                                           // 5
};

static int mode = ASLR_MODE_RANDOM;
static uint64 seed;    // base of the sequence
static int seed_fixed; // 1: sequence depends only on seed (reproducible)
static uint64 counter; // number of values handed out so far

// SplitMix64: a small and fast mixing function. It turns a counter into
// values that look random. It is NOT cryptographically secure.
static uint64
splitmix64(uint64 x)
{
  x += 0x9e3779b97f4a7c15UL;
  x = (x ^ (x >> 30)) * 0xbf58476d1ce4e5b9UL;
  x = (x ^ (x >> 27)) * 0x94d049bb133111ebUL;
  return x ^ (x >> 31);
}

// Next 64 random bits.
// The counter is increased atomically, so two CPUs that call exec at
// the same moment never get the same input. Unless a seed was fixed with
// aslrctl(), the cycle counter of the CPU is mixed in as well.
static uint64
aslr_rand(void)
{
  uint64 n = __sync_fetch_and_add(&counter, 1);
  uint64 x = seed + (n + 1) * 0x9e3779b97f4a7c15UL;

  if (!seed_fixed)
    x ^= r_time() * 0xff51afd7ed558ccdUL;
  return splitmix64(x);
}

// Choose the position of a region: a number in [0, 2^bits) that is
// added to the start of the window of that region. The meaning of the
// number depends on the mode.
uint64
aslr_pick(int region)
{
  uint64 top = (1UL << window_bits[region]) - 1; // the highest position

  if (mode == ASLR_MODE_RANDOM)
    return aslr_rand() & top; // the window size is a power of two
  return (highest[mode] >> region) & 1 ? top : 0;
}

// System call helper. newmode < 0 keeps the current mode. newseed != 0
// makes the sequence reproducible (it then depends only on the seed and
// on the order of exec calls); newseed == 0 means "unpredictable": the
// timer is mixed in again; newseed == ASLR_KEEP_SEED leaves the seed
// alone. Returns the mode in effect after the call, or -1 if newmode is
// not valid.
int
aslr_ctl(int newmode, uint64 newseed)
{
  if (newmode > ASLR_MODE_MAX)
    return -1;
  if (newmode >= 0)
    mode = newmode;
  if (newseed != ASLR_KEEP_SEED) {
    seed_fixed = newseed != 0;
    seed = newseed;
    counter = 0;
  }
  return mode;
}
