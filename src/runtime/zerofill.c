/* Zero fills of lazy memory: see include/o2n/zerofill.h. A game-thread
   object: no libnx, no newlib, no FP registers. */
#include "o2n/zerofill.h"

#include "o2n/commit.h"
#include "o2n/giveback.h"

O2nZeroFill g_o2n_zero_fill;

static void fill(void *ctx, uint64_t addr, uint64_t size)
{
    (void)ctx;
    o2n_memset_orig((void *)(uintptr_t)addr, 0, (size_t)size);
}

void *o2n_zero_fill(void *dst, int c, size_t n)
{
    (void)c;
    /* o2n-local: also what the game's own memory has given back. */
    const uint64_t at = (uintptr_t)dst;
    const bool own = __atomic_load_n(&g_o2n_gb.own, __ATOMIC_ACQUIRE) &&
                     __atomic_load_n(&g_o2n_gb.bits, __ATOMIC_ACQUIRE) &&
                     at - g_o2n_gb.base < g_o2n_gb.size && n <= g_o2n_gb.size - (at - g_o2n_gb.base);
    uint64_t skipped = own ? o2n_gb_zero_fill(&g_o2n_gb, at, n, fill, NULL)
                           : o2n_commit_zero_fill(&g_o2n_commit, at, n, fill, NULL);
    if (skipped) {
        __atomic_fetch_add(&g_o2n_zero_fill.skipped, skipped, __ATOMIC_RELAXED);
    }
    return dst;
}
