/* o2n-local: see o2n/cold.h. */
#include "o2n/cold.h"

#include <stdlib.h>
#include <string.h>

#define PAGE_LO(x) ((x) & ~(O2N_COLD_PAGE - 1))

static bool put(O2nCold *c, uint32_t at, uint64_t lo, uint64_t hi)
{
    if (c->n == c->cap) {
        uint32_t cap = c->cap ? c->cap * 2 : 4;
        O2nColdRun *r = realloc(c->run, cap * sizeof(*r));
        if (!r) {
            return false;
        }
        c->run = r;
        c->cap = cap;
    }
    memmove(&c->run[at + 1], &c->run[at], (c->n - at) * sizeof(c->run[0]));
    c->run[at] = (O2nColdRun){lo, hi, NULL};
    c->n++;
    return true;
}

bool o2n_cold_add(O2nCold *c, uint64_t off, uint64_t size, uint64_t pool_size)
{
    if (!size || off >= pool_size) {
        return true;
    }
    if (size > pool_size - off) {
        size = pool_size - off;
    }
    uint64_t lo = PAGE_LO(off), hi = PAGE_LO(off + size + O2N_COLD_PAGE - 1);
    if (hi > PAGE_LO(pool_size)) {
        hi = PAGE_LO(pool_size);
    }
    for (uint32_t i = 0; lo < hi;) {
        while (i < c->n && c->run[i].hi <= lo) {
            i++;
        }
        if (i < c->n && c->run[i].lo <= lo) {
            lo = c->run[i].hi;
            continue;
        }
        const uint64_t end = i < c->n && c->run[i].lo < hi ? c->run[i].lo : hi;
        if (i && !c->run[i - 1].map && c->run[i - 1].hi == lo) {
            c->run[i - 1].hi = end;
        } else if (i < c->n && !c->run[i].map && c->run[i].lo == end) {
            c->run[i].lo = lo;
        } else if (!put(c, i, lo, end)) {
            return false;
        }
        lo = end;
    }
    return true;
}

bool o2n_cold_tail(uint64_t off, uint64_t size, uint64_t pool_size, uint64_t *lo)
{
    *lo = PAGE_LO(pool_size);
    return *lo < pool_size && size && off < pool_size && size > (off < *lo ? *lo - off : 0);
}

void o2n_cold_join(O2nCold *c)
{
    uint32_t k = 0;
    for (uint32_t i = 1; i < c->n; i++) {
        O2nColdRun *a = &c->run[k];
        const O2nColdRun b = c->run[i];
        if (!a->map && !b.map && a->hi == b.lo) {
            a->hi = b.hi;
        } else {
            c->run[++k] = b;
        }
    }
    c->n = c->n ? k + 1 : 0;
}

bool o2n_cold_hit(const O2nCold *c, uint64_t lo, uint64_t hi)
{
    for (uint32_t i = 0; i < c->n; i++) {
        if (c->run[i].lo < hi && lo < c->run[i].hi) {
            return true;
        }
    }
    return false;
}

uint64_t o2n_cold_bytes(const O2nCold *c, bool mapped)
{
    uint64_t n = 0;
    for (uint32_t i = 0; i < c->n; i++) {
        n += !mapped || c->run[i].map ? c->run[i].hi - c->run[i].lo : 0;
    }
    return n;
}

void o2n_cold_free(O2nCold *c)
{
    free(c->run);
    memset(c, 0, sizeof(*c));
}
