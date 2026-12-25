#pragma once

/*
 * o2n-local: GPU-only pool memory the GPU has not used yet, kept compressed.
 *
 * A Switch 2 game may load the textures of menus and levels long before it
 * shows them: into memory it maps itself (svcMapPhysicalMemory), under NVN
 * pools the CPU may not touch, with no texture made in them yet. The console
 * has room for that; the Switch 1 has not. Such memory is read by nobody
 * until a texture or a buffer is made there, so its 64 KiB chunks are
 * compressed (LZ4, o2n/codec.h) into RAM compression's store and unmapped
 * (src/runtime/zram.c), and brought back before the first use.
 *
 * It adds a third state to the give-back's chunks (o2n/giveback.h):
 *
 *   bit clear, word 0      mapped, as the game left it
 *   bit set,   word 0      given back: reads zero when mapped again
 *   bit set,   word n      packed: page n - 1 of the store holds its copy
 *   any bit,   word BUSY   moving between those states; everybody waits
 *   bit set,   word on the card (o2n/cardstore.h): packed, its copy in a file
 *
 * The word is taken (0 or n to BUSY) before anything about the chunk
 * changes, so one thread at a time moves it. The packer sets BUSY, then (after
 * a fence) looks whether the pool is still unused; a thread that starts to
 * use the pool says so first and then (after a fence) waits while a chunk is
 * BUSY: one of them sees the other. A thread that touches a packed chunk
 * faults, and the exception entry brings it back (o2n_own_fault).
 *
 * Portable: the kernel calls and the store come in ops; tested on the host.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "o2n/giveback.h"

#define O2N_OWN_BUSY 0xffffffffu
#define O2N_OWN_PAGE 0x1000u
/* map_wait: not now, the fault comes again (never a kernel result). */
#define O2N_OWN_RC_LATER 2u
#define O2N_OWN_LEAF_SHIFT 10 /* chunks a leaf covers: 64 MiB */
#define O2N_OWN_LEAF (1u << O2N_OWN_LEAF_SHIFT)
/* A copy (its 2-byte size and the LZ4) takes at most three quarters of the
   chunk's pages. */
#define O2N_OWN_CAP ((size_t)(O2N_GB_CHUNK / 4 * 3 - 2))

typedef struct {
    uint32_t (*map)(uint64_t addr, uint64_t size);   /* svcMapPhysicalMemory */
    uint32_t (*unmap)(uint64_t addr, uint64_t size); /* svcUnmapPhysicalMemory */
    /* map for the exception entry: waits for memory when there is none. */
    uint32_t (*map_wait)(uint64_t addr, uint64_t size);
    uint32_t (*protect)(uint64_t addr, uint64_t size, bool writable);
    bool (*plain)(uint64_t addr, uint64_t size);
    int (*copy)(void *dst, const void *src, size_t n); /* a safe read: 0, or -1 */
    void (*flush)(uint64_t addr, uint64_t size);       /* CPU cache to memory */
    void (*wait)(void);                                /* a short sleep */
    /* The store. room: a place for a copy of n bytes is certain, whatever
       happens to the memory meanwhile (false: there is none now); then put
       (after the chunk's memory went) stores it and gives its word, or
       room_drop gives the place up. Packer only. */
    bool (*room)(size_t n);
    uint32_t (*put)(uint64_t idx, const uint8_t *z, size_t n);
    void (*room_drop)(void);
    const uint8_t *(*at)(uint32_t word); /* any thread */
    /* o2n-local: the chunk of a copy on the SD card (o2n/cardstore.h) decoded to
       dst; waits for the card. NULL: none goes there. */
    bool (*load)(uint32_t word, uint8_t *dst);
    void (*drop)(uint32_t word);         /* any thread */
    /* No other thread runs from hush to unhush (o2n/hush.h); held: that is still
       so. All NULL: a chunk other threads may use comes back with a moment in
       which each of its pages reads zero. */
    void (*hush)(void);
    bool (*held)(void);
    void (*unhush)(void);
} O2nOwnOps;

typedef struct {
    O2nGiveback *g;
    const O2nOwnOps *ops;
    uint32_t **leaf; /* tops pointers, NULL until a chunk there is packed */
    uint32_t tops;
    uint8_t *dec;    /* packer: a decoded chunk */
    uint8_t *cmp;    /* packer: the chunk as it is once nobody can write it */
    uint8_t *ent;    /* exception entry: a decoded chunk */
    /* The memory finalized pools left stays compressed too (o2n/giveback.h
       O2nGbKeep). A bit a chunk: no live pool has it for itself. Only such a
       chunk may be packed for a finalized pool, and other threads may use it
       at any time, so it comes back a page at a time, whoever asks. */
    uint64_t *loose;
    uint8_t *sh;     /* o2n_own_unpack, those chunks: a decoded one (sh_lock) */
    uint32_t sh_lock;
    /* Counters (relaxed). */
    uint64_t now;      /* chunks packed now */
    uint64_t made;     /* chunks packed in all */
    uint64_t zero;     /* all-zero chunks given back instead */
    uint64_t refused;  /* taken by nobody: in use, or not plain memory */
    uint64_t changed;  /* written since the copy was made */
    uint64_t noroom;   /* no place in the store */
    uint64_t failed;   /* unmaps the kernel refused */
    uint64_t back;     /* brought back for the GPU, a texture or the runtime */
    uint64_t touched;  /* brought back because a CPU thread touched them */
    uint64_t dropped;  /* copies nobody needed any more */
    uint64_t bad;      /* copies that did not decode (their chunk reads zero) */
    uint64_t back_fail; /* maps that failed for want of memory */
    uint64_t apart;     /* came back a page at a time, for want of memory */
} O2nOwnPack;

typedef enum {
    O2N_OWN_PACKED,  /* its memory is away, the copy in the store */
    O2N_OWN_ZERO,    /* its memory is away; it was all zero */
    O2N_OWN_REFUSED, /* left: in use now, or not plain memory */
    O2N_OWN_CHANGED, /* left: not what was read before */
    O2N_OWN_NOROOM,  /* left: no place for the copy */
    O2N_OWN_FAILED,  /* left: the kernel did not let its memory go */
} O2nOwnResult;

/* Whether the pool is still unused and [addr, addr + size) may go. */
typedef bool (*O2nOwnMayFn)(void *ctx, uint64_t addr, uint64_t size);

/* The word of chunk idx (0: not packed). Any thread. */
uint32_t o2n_own_word(const O2nOwnPack *p, uint64_t idx);
/* Its place, or NULL while its leaf does not exist. */
uint32_t *o2n_own_ref(const O2nOwnPack *p, uint64_t idx);

/* Packer (one thread at a time). z: the 2-byte size and the LZ4 of the chunk
   as read a moment ago, n its LZ4 bytes; n 0: it read all zero. The leaf must
   exist. */
O2nOwnResult o2n_own_pack(O2nOwnPack *p, uint64_t idx, const uint8_t *z, size_t n,
                          O2nOwnMayFn may, void *ctx);

/* Any thread: brings chunk idx back if it is packed (waits while it is
   BUSY). 0, or the map's result (it then stays packed). Only while no CPU
   thread uses the chunk. */
uint32_t o2n_own_unpack(O2nOwnPack *p, uint64_t idx);

/* The same while CPU threads may use the chunk (as o2n_own_fault). It is
   what o2n_own_unpack does itself for a loose chunk. */
uint32_t o2n_own_unpack_shared(O2nOwnPack *p, uint64_t idx);

/* The chunks of [addr, addr + size) become loose (on: those wholly inside) or
   no longer are (those it touches). Then: whether one was. Atomics only. A
   pool is made: first this, then the look at the chunks' words; the packer
   says BUSY first, then looks at the bit. */
bool o2n_own_loose(O2nOwnPack *p, uint64_t addr, uint64_t size, bool on);
bool o2n_own_is_loose(const O2nOwnPack *p, uint64_t idx);

/* Exception entry (one thread at a time), for a chunk whose bit is set: 0
   it is back, 1 it is not packed (map zeros), 2 it is moving (try again),
   else the map's result. Other CPU threads may use the chunk: they do not run
   while it is filled (hush), and words they write all the same are kept. */
uint32_t o2n_own_fault(O2nOwnPack *p, uint64_t idx);

/* Any thread: the content of chunk idx is not needed: its copy is freed. Its
   bit stays set (it reads zero when mapped again). */
void o2n_own_drop(O2nOwnPack *p, uint64_t idx);

/* Waits while a chunk that [addr, addr + size) touches is BUSY. */
void o2n_own_settle(O2nOwnPack *p, uint64_t addr, uint64_t size);
