#pragma once

/*
 * o2n-local: compressed copies kept in a file on the SD card.
 *
 * The runtime keeps memory the game leaves alone compressed in RAM (o2n/zram.h,
 * o2n/ownpack.h). With this store the copies nobody has asked for lately go on
 * to a file of fixed size, and their RAM is given back as well.
 *
 * The file is a row of blocks. A block is written once, whole, from copies
 * gathered in RAM, read back and compared before any copy in RAM is freed,
 * and written again only when none of its copies is in use any more. A
 * chunk's word names the copy: O2N_CARD_WORD, the block, and the copy's place
 * in it. Each copy carries the number of its block's write and a hash, so an
 * old or damaged one is noticed.
 *
 * One thread, the card's, does all the reading, writing and decoding from the
 * file. It never touches memory the game may have lost, takes no lock and
 * waits for nobody but the card. Others ask it (o2n_card_load) and wait; the
 * exception entry too.
 *
 * Moving a copy: its word is taken (n to BUSY) for the moment the copy is
 * read and set back; once the block is on the card it is taken again and
 * compared with what was written, for the chunk may have come back and gone
 * again meanwhile.
 *
 * Portable: the card and the words come in ops; tested on the host.
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/* Bits 24..31 of a word on the card are 0xc0: none in RAM comes that far
   (pages from 1 on; 0x80000000 and up for the units of shared ones, zram.c). */
#define O2N_CARD_WORD 0xc0000000u
#define O2N_CARD_BUSY 0xffffffffu /* O2N_OWN_BUSY, O2N_ZREC_BUSY */
#define O2N_CARD_BLOCK (256u << 10)
#define O2N_CARD_ALIGN 64u
#define O2N_CARD_PLACES (O2N_CARD_BLOCK / O2N_CARD_ALIGN) /* 12 bits */
#define O2N_CARD_BLOCKS_MAX 4096u                         /* 12 bits: 1 GiB */
#define O2N_CARD_HEAD 16u
#define O2N_CARD_CHUNK 0x10000u /* what a copy decodes to */
#define O2N_CARD_CACHE 6u       /* blocks kept in RAM */
#define O2N_CARD_REQS 16u
#define O2N_CARD_ITEMS 512u /* copies a block holds at most */
#define O2N_CARD_TRIES 3u

typedef struct {
    int (*read)(uint64_t off, void *dst, size_t n);        /* 0, or an error */
    int (*write)(uint64_t off, const void *src, size_t n); /* 0, or an error */
    void (*wait)(void); /* a short sleep, for the threads that ask */
    void (*ring)(void); /* wakes the card's thread */
} O2nCardOps;

/* Words of chunks whose copies may move to the card. Card thread. */
typedef struct {
    uint64_t n; /* chunk indices 0..n - 1 */
    /* The first chunk from idx on that may go now (n: none), its word's place
       and the word as it was read. */
    uint64_t (*next)(uint64_t idx, uint32_t **ref, uint32_t *word);
    const uint8_t *(*at)(uint32_t word); /* the copy in RAM: 2-byte size, LZ4 */
    void (*drop)(uint32_t word);         /* frees it; the chunk's word is BUSY */
} O2nCardSource;

typedef struct {
    uint32_t state, word, ok;
    uint8_t *dst;
} O2nCardReq;

typedef struct {
    const O2nCardOps *ops;
    uint32_t blocks;
    uint32_t *live; /* copies in use, per block */
    uint32_t *seq;  /* the number of its last write, per block */
    uint8_t *cache[O2N_CARD_CACHE];
    uint32_t cached[O2N_CARD_CACHE]; /* its block + 1; 0: none */
    uint64_t used[O2N_CARD_CACHE], clock;
    uint8_t *batch;
    uint32_t cursor;
    bool broken; /* a write failed: nothing goes to the card any more */
    O2nCardReq req[O2N_CARD_REQS];
    /* Counters (relaxed). */
    uint64_t now, bytes;      /* copies on the card now; bytes gone there in all */
    uint64_t moved, raced;    /* gone to the card in all; changed meanwhile */
    uint64_t written, reads;  /* blocks written; read for somebody */
    uint64_t loads, bad;      /* copies asked for; not to be had */
    uint64_t retries, nofree; /* reads tried again; no free block */
} O2nCard;

static inline bool o2n_card_word(uint32_t w)
{
    return w >> 24 == O2N_CARD_WORD >> 24;
}

/* Any thread but the card's: the chunk of the copy at word (BUSY in the
   chunk's word meanwhile) decoded to dst, 64 KiB, mapped and writable. False
   if the card does not give it: dst is undefined then. */
bool o2n_card_load(O2nCard *c, uint32_t word, uint8_t *dst);

/* Any thread: the copy at word is not needed any more. */
void o2n_card_drop(O2nCard *c, uint32_t word);

/* Card thread: answers what was asked. Whether there was anything. */
bool o2n_card_serve(O2nCard *c);

typedef enum {
    O2N_CARD_MOVED,  /* a block was written; its copies' RAM is free */
    O2N_CARD_LITTLE, /* to the end fewer than least bytes may go: nothing written */
    O2N_CARD_FULL,   /* no free block in the file */
    O2N_CARD_ERROR,  /* the card failed; no copy was lost, none goes there any more */
} O2nCardResult;

/* Card thread: gathers a block of copies from *at on (moved on), writes and
   checks it, and frees them in RAM. *freed: how many went. */
O2nCardResult o2n_card_move(O2nCard *c, const O2nCardSource *s, uint64_t *at, size_t least,
                            uint32_t *freed);
