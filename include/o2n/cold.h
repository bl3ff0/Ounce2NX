/*
 * o2n-local: cold pools. The parts of a memory pool its textures lie in, as
 * runs of whole GPU pages (64 KiB, counted from the pool's start), so that
 * just those are mapped for the GPU when a command uses them and taken out
 * again when nothing has for a while (nvn_cold.inc). Memory the GPU does not
 * map can be kept compressed (o2n/ownpack.h).
 */
#ifndef O2N_COLD_H
#define O2N_COLD_H

#include <stdbool.h>
#include <stdint.h>

#define O2N_COLD_PAGE 0x10000ull

typedef struct {
    uint64_t lo, hi; /* pool offsets, multiples of O2N_COLD_PAGE */
    void *map;       /* its GPU mapping (NULL: none) */
} O2nColdRun;

typedef struct {
    O2nColdRun *run; /* by offset, no two overlap */
    uint32_t n, cap;
} O2nCold;

/* Covers the whole pages of a pool of pool_size bytes that [off, off + size)
   touches. Pages a run has already stay as they are, the rest get runs with no
   mapping. The pool's last page, when it ends inside one, is never part of a
   run (o2n_cold_tail). false: no memory for the list. */
bool o2n_cold_add(O2nCold *c, uint64_t off, uint64_t size, uint64_t pool_size);
/* Whether [off, off + size) reaches the pool's last page and the pool ends
   inside it; *lo: where that page starts. */
bool o2n_cold_tail(uint64_t off, uint64_t size, uint64_t pool_size, uint64_t *lo);
/* Makes one run of neighbours that have no mapping. */
void o2n_cold_join(O2nCold *c);
/* Whether a run overlaps [lo, hi). */
bool o2n_cold_hit(const O2nCold *c, uint64_t lo, uint64_t hi);
/* Bytes in runs (mapped: only in those that have a mapping). */
uint64_t o2n_cold_bytes(const O2nCold *c, bool mapped);
/* The list only: mappings are the caller's. */
void o2n_cold_free(O2nCold *c);

#endif
