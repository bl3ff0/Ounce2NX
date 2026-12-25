/* o2n-local: compressed copies kept in a file on the SD card. See
   o2n/cardstore.h. Portable. */

#include "o2n/cardstore.h"

#include <string.h>

#include "o2n/codec.h"

enum { REQ_FREE, REQ_TAKEN, REQ_ASKED, REQ_DONE };

/* A copy in a block: this, then its 2-byte size and the LZ4. */
typedef struct {
    uint32_t seq, hash, n, word;
} Head;
_Static_assert(sizeof(Head) == O2N_CARD_HEAD, "a copy's head");
_Static_assert(O2N_CARD_PLACES * O2N_CARD_ALIGN == O2N_CARD_BLOCK && O2N_CARD_PLACES <= 4096 &&
                   O2N_CARD_BLOCKS_MAX <= 4096,
               "a word's bits");

static void count(uint64_t *c, uint64_t n)
{
    __atomic_add_fetch(c, n, __ATOMIC_RELAXED);
}

static uint32_t hash(const uint8_t *p, size_t n, uint32_t seq, uint32_t word)
{
    uint64_t h = 0x9e3779b97f4a7c15ull ^ ((uint64_t)word << 32 | seq) ^ n;
    while (n >= 8) {
        uint64_t w;
        memcpy(&w, p, 8);
        h = (h ^ w) * 0xff51afd7ed558ccdull;
        h ^= h >> 32;
        p += 8;
        n -= 8;
    }
    uint64_t w = 0;
    memcpy(&w, p, n);
    h = (h ^ w) * 0xc4ceb9fe1a85ec53ull;
    return (uint32_t)(h ^ h >> 32);
}

static uint32_t word_block(uint32_t w)
{
    return w >> 12 & 0xfff;
}

static uint32_t word_off(uint32_t w)
{
    return (w & 0xfff) * O2N_CARD_ALIGN;
}

static size_t copy_size(const uint8_t *z)
{
    return ((size_t)z[0] | (size_t)z[1] << 8) + 2;
}

static uint32_t room(size_t n)
{
    return (uint32_t)((n + O2N_CARD_HEAD + O2N_CARD_ALIGN - 1) & ~(size_t)(O2N_CARD_ALIGN - 1));
}

/* --- the threads that ask ------------------------------------------------- */

bool o2n_card_load(O2nCard *c, uint32_t word, uint8_t *dst)
{
    count(&c->loads, 1);
    for (;;) {
        for (uint32_t i = 0; i < O2N_CARD_REQS; i++) {
            O2nCardReq *r = &c->req[i];
            uint32_t none = REQ_FREE;
            if (__atomic_load_n(&r->state, __ATOMIC_RELAXED) != REQ_FREE ||
                !__atomic_compare_exchange_n(&r->state, &none, REQ_TAKEN, false, __ATOMIC_ACQUIRE,
                                             __ATOMIC_RELAXED)) {
                continue;
            }
            r->word = word;
            r->dst = dst;
            __atomic_store_n(&r->state, REQ_ASKED, __ATOMIC_RELEASE);
            c->ops->ring();
            while (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != REQ_DONE) {
                c->ops->wait();
            }
            bool ok = r->ok != 0;
            __atomic_store_n(&r->state, REQ_FREE, __ATOMIC_RELEASE);
            return ok;
        }
        c->ops->wait(); /* every place taken: one is free in a moment */
    }
}

void o2n_card_drop(O2nCard *c, uint32_t word)
{
    __atomic_sub_fetch(&c->now, 1, __ATOMIC_RELAXED);
    /* Last: with none left the card's thread may write the block anew. */
    __atomic_sub_fetch(&c->live[word_block(word)], 1, __ATOMIC_RELEASE);
}

/* --- the card's thread ---------------------------------------------------- */

static int find(const O2nCard *c, uint32_t block)
{
    for (uint32_t i = 0; i < O2N_CARD_CACHE; i++) {
        if (c->cached[i] == block + 1) {
            return (int)i;
        }
    }
    return -1;
}

static uint32_t oldest(const O2nCard *c)
{
    uint32_t o = 0;
    for (uint32_t i = 0; i < O2N_CARD_CACHE; i++) {
        if (!c->cached[i]) {
            return i;
        }
        if (c->used[i] < c->used[o]) {
            o = i;
        }
    }
    return o;
}

/* The block's place in the cache, read if it is not there; -1: the card gave
   an error. */
static int have(O2nCard *c, uint32_t block)
{
    int i = find(c, block);
    if (i < 0) {
        i = (int)oldest(c);
        c->cached[i] = 0;
        if (c->ops->read((uint64_t)block * O2N_CARD_BLOCK, c->cache[i], O2N_CARD_BLOCK)) {
            return -1;
        }
        c->cached[i] = block + 1;
        count(&c->reads, 1);
    }
    c->used[i] = ++c->clock;
    return i;
}

/* The copy at word in its block b: its LZ4 and *n, or NULL if it is not the
   one that was written there. */
static const uint8_t *copy_in(const O2nCard *c, const uint8_t *b, uint32_t word, size_t *n)
{
    const uint32_t off = word_off(word);
    Head h;
    memcpy(&h, b + off, sizeof(h));
    const uint8_t *z = b + off + O2N_CARD_HEAD;
    if (h.seq != c->seq[word_block(word)] || h.word != word || h.n < 3 ||
        h.n > O2N_CARD_BLOCK - O2N_CARD_HEAD - off || h.hash != hash(z, h.n, h.seq, word) ||
        copy_size(z) != h.n) {
        return NULL;
    }
    *n = h.n - 2;
    return z + 2;
}

static bool give(O2nCard *c, uint32_t word, uint8_t *dst)
{
    const uint32_t block = word_block(word);
    if (!o2n_card_word(word) || block >= c->blocks) {
        return false;
    }
    for (uint32_t t = 0; t < O2N_CARD_TRIES; t++) {
        int i = have(c, block);
        if (i >= 0) {
            size_t n = 0;
            const uint8_t *z = copy_in(c, c->cache[i], word, &n);
            if (z && o2n_lz4_decompress(z, n, dst, O2N_CARD_CHUNK) == (long)O2N_CARD_CHUNK) {
                return true;
            }
            c->cached[i] = 0; /* read it again */
        }
        count(&c->retries, 1);
        c->ops->wait();
    }
    return false;
}

static void answer(O2nCard *c, O2nCardReq *r)
{
    r->ok = give(c, r->word, r->dst);
    if (!r->ok) {
        count(&c->bad, 1);
    }
    __atomic_store_n(&r->state, REQ_DONE, __ATOMIC_RELEASE);
}

bool o2n_card_serve(O2nCard *c)
{
    bool any = false;
    /* First what the cached blocks hold, then one from another block. */
    for (uint32_t pass = 0; pass < 2; pass++) {
        for (uint32_t i = 0; i < O2N_CARD_REQS; i++) {
            O2nCardReq *r = &c->req[i];
            if (__atomic_load_n(&r->state, __ATOMIC_ACQUIRE) != REQ_ASKED ||
                (!pass && find(c, word_block(r->word)) < 0)) {
                continue;
            }
            answer(c, r);
            any = true;
            if (pass) {
                return true;
            }
        }
    }
    return any;
}

typedef struct {
    uint32_t *ref;
    uint32_t was, word;
} Item;

static uint32_t free_block(O2nCard *c)
{
    for (uint32_t k = 0; k < c->blocks; k++) {
        uint32_t b = (c->cursor + k) % c->blocks;
        if (!__atomic_load_n(&c->live[b], __ATOMIC_ACQUIRE)) {
            return b;
        }
    }
    return UINT32_MAX;
}

static bool take(uint32_t *ref, uint32_t was)
{
    return __atomic_compare_exchange_n(ref, &was, O2N_CARD_BUSY, false, __ATOMIC_ACQ_REL,
                                       __ATOMIC_ACQUIRE);
}

O2nCardResult o2n_card_move(O2nCard *c, const O2nCardSource *s, uint64_t *at, size_t least,
                            uint32_t *freed)
{
    static Item it[O2N_CARD_ITEMS]; /* one card thread */
    uint32_t n = 0, off = 0;
    uint64_t i = *at;
    *freed = 0;
    if (c->broken) {
        return O2N_CARD_ERROR;
    }
    const uint32_t block = free_block(c);
    if (block == UINT32_MAX) {
        count(&c->nofree, 1);
        return O2N_CARD_FULL;
    }
    const uint32_t seq = c->seq[block] + 1;
    while (n < O2N_CARD_ITEMS) {
        uint32_t *ref = NULL, was = 0;
        i = s->next(i, &ref, &was);
        if (i >= s->n) {
            break;
        }
        if (!take(ref, was)) {
            i++; /* it moves right now */
            continue;
        }
        const uint8_t *z = s->at(was);
        const size_t size = copy_size(z);
        const bool fits = off + room(size) <= O2N_CARD_BLOCK;
        if (fits) {
            memcpy(c->batch + off + O2N_CARD_HEAD, z, size);
        }
        __atomic_store_n(ref, was, __ATOMIC_RELEASE);
        if (!fits) {
            break;
        }
        const uint32_t word = O2N_CARD_WORD | block << 12 | off / O2N_CARD_ALIGN;
        const Head h = {seq, hash(c->batch + off + O2N_CARD_HEAD, size, seq, word),
                        (uint32_t)size, word};
        memcpy(c->batch + off, &h, sizeof(h));
        it[n++] = (Item){ref, was, word};
        off += room(size);
        i++;
    }
    if (!n || (off < least && i >= s->n)) {
        *at = s->n;
        return O2N_CARD_LITTLE;
    }
    memset(c->batch + off, 0, O2N_CARD_BLOCK - off);
    /* The block is this thread's: none of its copies is in use. What the
       cache holds of it is old from here on. */
    int k = find(c, block);
    if (k >= 0) {
        c->cached[k] = 0;
    }
    c->seq[block] = seq;
    bool ok = false;
    for (uint32_t t = 0; t < O2N_CARD_TRIES && !ok; t++) {
        if (c->ops->write((uint64_t)block * O2N_CARD_BLOCK, c->batch, O2N_CARD_BLOCK)) {
            continue;
        }
        k = (int)oldest(c);
        c->cached[k] = 0;
        if (c->ops->read((uint64_t)block * O2N_CARD_BLOCK, c->cache[k], O2N_CARD_BLOCK)) {
            continue;
        }
        ok = !memcmp(c->cache[k], c->batch, O2N_CARD_BLOCK);
    }
    if (!ok) {
        c->broken = true;
        return O2N_CARD_ERROR;
    }
    c->cached[k] = block + 1;
    c->used[k] = ++c->clock;
    count(&c->written, 1);
    c->cursor = (block + 1) % c->blocks;
    /* All of them in use before the first word names one. */
    __atomic_store_n(&c->live[block], n, __ATOMIC_RELEASE);
    __atomic_add_fetch(&c->now, n, __ATOMIC_RELAXED);
    for (uint32_t j = 0; j < n; j++) {
        const uint8_t *z = c->batch + word_off(it[j].word) + O2N_CARD_HEAD;
        if (!take(it[j].ref, it[j].was)) {
            o2n_card_drop(c, it[j].word); /* brought back or forgotten meanwhile */
            count(&c->raced, 1);
            continue;
        }
        const uint8_t *now = s->at(it[j].was);
        if (copy_size(now) != copy_size(z) || memcmp(now, z, copy_size(z))) {
            __atomic_store_n(it[j].ref, it[j].was, __ATOMIC_RELEASE);
            o2n_card_drop(c, it[j].word); /* another copy in the same place */
            count(&c->raced, 1);
            continue;
        }
        s->drop(it[j].was);
        __atomic_store_n(it[j].ref, it[j].word, __ATOMIC_RELEASE);
        count(&c->bytes, copy_size(z));
        count(&c->moved, 1);
        ++*freed;
    }
    *at = i;
    return O2N_CARD_MOVED;
}
