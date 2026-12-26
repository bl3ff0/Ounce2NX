/* o2n-local: texture_extra_mib, sharper textures within a budget of memory.
 * Pure arithmetic (nvn.c tex_extra), tested on the host. */
#ifndef O2N_TEXBUDGET_H
#define O2N_TEXBUDGET_H

#include <stdint.h>

#define O2N_TEX_CHUNK (64ull << 10)    /* the unit cut levels' memory is given back in */
#define O2N_TEX_RESERVE (320ull << 20) /* below this free, only levels that cost nothing */

/* Bytes of [at, at + lead) that lie in whole chunks: what a cut gives back. */
static inline uint64_t o2n_tex_given(uint64_t at, uint64_t lead)
{
    uint64_t lo = (at + O2N_TEX_CHUNK - 1) & ~(O2N_TEX_CHUNK - 1);
    uint64_t hi = (at + lead) & ~(O2N_TEX_CHUNK - 1);
    return hi > lo ? hi - lo : 0;
}

/* The longest side a w x h texture is brought up to, cap for a square power
   of two: half as long again for other sides, more for strips 4:1 or longer. */
static inline uint32_t o2n_tex_target_side(uint32_t w, uint32_t h, uint32_t cap)
{
    uint32_t side = w > h ? w : h, shortest = w < h ? w : h;
    uint32_t lim = cap + (side & (side - 1) ? cap / 2 : 0);
    if (shortest && lim < 512 && side / shortest >= 4) {
        uint64_t l = (uint64_t)lim * (side / shortest);
        lim = l > 512 ? 512 : (uint32_t)l;
    }
    return lim;
}

/* Levels to leave out, from k0 (today's) down to target at the least, while
   what is no longer given back fits in room. lead[k]: bytes before level k of
   a texture at address at, for k = 0..k0. *cost: those bytes. A level whose
   bytes would not be given back costs nothing and is always kept. */
static inline uint32_t o2n_tex_keep(uint64_t at, const uint64_t *lead, uint32_t k0,
                                    uint32_t target, uint64_t room, uint64_t *cost)
{
    uint32_t k = k0;
    *cost = 0;
    while (k > target) {
        uint64_t c = o2n_tex_given(at, lead[k0]) - o2n_tex_given(at, lead[k - 1]);
        if (c > room) {
            break;
        }
        k--;
        *cost = c;
    }
    return k;
}

#endif
