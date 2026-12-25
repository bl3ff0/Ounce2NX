/* o2n-local: GPU-only pool memory kept compressed until its first use. See
   o2n/ownpack.h. Portable. */

#include "o2n/ownpack.h"

#include <string.h>

#include "o2n/codec.h"
#include "o2n/cardstore.h"

static void count(uint64_t *c)
{
    __atomic_add_fetch(c, 1, __ATOMIC_RELAXED);
}

uint32_t *o2n_own_ref(const O2nOwnPack *p, uint64_t idx)
{
    uint64_t t = idx >> O2N_OWN_LEAF_SHIFT;
    uint32_t *l = p->leaf && t < p->tops ? __atomic_load_n(&p->leaf[t], __ATOMIC_ACQUIRE) : NULL;
    return l ? &l[idx & (O2N_OWN_LEAF - 1)] : NULL;
}

uint32_t o2n_own_word(const O2nOwnPack *p, uint64_t idx)
{
    const uint32_t *w = o2n_own_ref(p, idx);
    return w ? __atomic_load_n(w, __ATOMIC_ACQUIRE) : 0;
}

static uint64_t chunk_at(const O2nOwnPack *p, uint64_t idx)
{
    return p->g->base + (idx << O2N_GB_SHIFT);
}

/* The copy at word w decoded into dst; an undecodable one reads zero. */
static void decode(O2nOwnPack *p, uint32_t w, uint8_t *dst)
{
    bool ok;
    if (o2n_card_word(w)) {
        ok = p->ops->load && p->ops->load(w, dst);
    } else {
        const uint8_t *z = p->ops->at(w);
        size_t n = (size_t)z[0] | (size_t)z[1] << 8;
        ok = o2n_lz4_decompress(z + 2, n, dst, O2N_GB_CHUNK) == (long)O2N_GB_CHUNK;
    }
    if (!ok) {
        memset(dst, 0, O2N_GB_CHUNK);
        count(&p->bad);
    }
}

static bool all_zero(const uint8_t *b)
{
    const uint64_t *w = (const uint64_t *)(const void *)b;
    uint64_t any = 0;
    for (size_t i = 0; i < O2N_GB_CHUNK / 8; i++) {
        any |= w[i];
    }
    return !any;
}

O2nOwnResult o2n_own_pack(O2nOwnPack *p, uint64_t idx, const uint8_t *z, size_t n,
                          O2nOwnMayFn may, void *ctx)
{
    const O2nOwnOps *o = p->ops;
    const uint64_t at = chunk_at(p, idx), size = O2N_GB_CHUNK;
    uint32_t *w = o2n_own_ref(p, idx), none = 0;
    if (!w || o2n_gb_is_out(p->g, at) ||
        !__atomic_compare_exchange_n(w, &none, O2N_OWN_BUSY, false, __ATOMIC_SEQ_CST,
                                     __ATOMIC_ACQUIRE)) {
        count(&p->refused);
        return O2N_OWN_REFUSED;
    }
    /* BUSY first, then the look at the pool; whoever begins to use the pool
       says so first and then looks for BUSY. */
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    if (o2n_gb_is_out(p->g, at) || !may(ctx, at, size) || !o->plain(at, size) ||
        o->protect(at, size, false)) {
        __atomic_store_n(w, 0, __ATOMIC_RELEASE);
        count(&p->refused);
        return O2N_OWN_REFUSED;
    }
    /* Nobody can write it now: the copy must be what the memory holds (not
       what the CPU's cache may hold of it). */
    o->flush(at, size);
    bool same = o->copy(p->cmp, (const void *)(uintptr_t)at, (size_t)size) == 0;
    if (same && n) {
        same = o2n_lz4_decompress(z + 2, n, p->dec, (size_t)size) == (long)size &&
               !memcmp(p->dec, p->cmp, (size_t)size);
    } else if (same) {
        same = all_zero(p->cmp);
    }
    O2nOwnResult r = O2N_OWN_PACKED;
    if (!same) {
        r = O2N_OWN_CHANGED;
        count(&p->changed);
    } else if (n && !o->room(n + 2)) {
        r = O2N_OWN_NOROOM;
        count(&p->noroom);
    } else {
        /* The bit before the memory goes: a touch then finds it set, and the
           word BUSY. */
        o2n_gb_mark(p->g, idx);
        if (o->unmap(at, size)) {
            o2n_gb_unmark(p->g, idx, true);
            if (n) {
                o->room_drop();
            }
            r = O2N_OWN_FAILED;
            count(&p->failed);
        }
    }
    if (r != O2N_OWN_PACKED) {
        o->protect(at, size, true);
        __atomic_store_n(w, 0, __ATOMIC_RELEASE);
        return r;
    }
    if (!n) {
        count(&p->zero);
        __atomic_store_n(w, 0, __ATOMIC_RELEASE);
        return O2N_OWN_ZERO;
    }
    uint32_t word = o->put(idx, z, n + 2);
    count(&p->now);
    count(&p->made);
    __atomic_store_n(w, word, __ATOMIC_RELEASE);
    return O2N_OWN_PACKED;
}

/* Takes the word of a packed chunk: its value, or 0 when it is not packed
   (waits while it is BUSY). */
static uint32_t take(O2nOwnPack *p, uint32_t *w)
{
    for (;;) {
        uint32_t r = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        if (!r) {
            return 0;
        }
        if (r == O2N_OWN_BUSY) {
            p->ops->wait();
        } else if (__atomic_compare_exchange_n(w, &r, O2N_OWN_BUSY, false, __ATOMIC_ACQ_REL,
                                               __ATOMIC_ACQUIRE)) {
            return r;
        }
    }
}

/* The chunk is whole again: mapped for everybody, its copy freed. */
static void done(O2nOwnPack *p, uint64_t idx, uint32_t *w, uint32_t r, uint64_t *counter)
{
    o2n_gb_unmark(p->g, idx, false);
    p->ops->drop(r);
    __atomic_sub_fetch(&p->now, 1, __ATOMIC_RELAXED);
    count(counter);
    __atomic_store_n(w, 0, __ATOMIC_RELEASE);
}

/* A page that is mapped, from its copy. What another thread wrote to it stays:
   only zero words are filled. alone: no other thread runs. */
static void fill_page(uint64_t at, const uint8_t *s, bool alone)
{
    uint64_t *d = (uint64_t *)(uintptr_t)at;
    const uint64_t *v = (const uint64_t *)(const void *)s;
    if (alone) {
        for (size_t i = 0; i < O2N_OWN_PAGE / 8; i++) {
            d[i] = d[i] ? d[i] : v[i];
        }
        return;
    }
    for (size_t i = 0; i < O2N_OWN_PAGE / 8; i++) {
        uint64_t zero = 0;
        if (v[i]) {
            __atomic_compare_exchange_n(&d[i], &zero, v[i], false, __ATOMIC_RELAXED,
                                        __ATOMIC_RELAXED);
        }
    }
}

/* The chunk from its decoded copy s, while other threads may use it. A page
   reads zero from its map on, and a thread that read it before it was filled
   would go on with zeros: no other thread runs meanwhile (o2n/hush.h). Without
   the memory for the whole chunk, a page at a time, with map's waits for
   memory and without that. 0, or the map's result: the pages before that one
   are there, and the next try finds them so. */
static uint32_t fill(O2nOwnPack *p, uint64_t at, const uint8_t *s,
                     uint32_t (*map)(uint64_t addr, uint64_t size))
{
    const O2nOwnOps *o = p->ops;
    if (o->hush) {
        o->hush();
        const uint32_t rc = o->map(at, O2N_GB_CHUNK);
        for (uint64_t off = 0; !rc && off < O2N_GB_CHUNK; off += O2N_OWN_PAGE) {
            fill_page(at + off, s + off, o->held());
        }
        o->unhush();
        if (!rc) {
            o->flush(at, O2N_GB_CHUNK);
            return 0;
        }
        count(&p->apart);
    }
    for (uint64_t off = 0; off < O2N_GB_CHUNK; off += O2N_OWN_PAGE) {
        uint32_t rc = map(at + off, O2N_OWN_PAGE);
        if (rc) {
            return rc;
        }
        fill_page(at + off, s + off, false);
        o->flush(at + off, O2N_OWN_PAGE);
    }
    return 0;
}

bool o2n_own_is_loose(const O2nOwnPack *p, uint64_t idx)
{
    return p->loose && ((__atomic_load_n(&p->loose[idx / 64], __ATOMIC_SEQ_CST) >> (idx % 64)) & 1);
}

bool o2n_own_loose(O2nOwnPack *p, uint64_t addr, uint64_t size, bool on)
{
    const O2nGiveback *g = p->g;
    const uint64_t end = addr + size, mask = O2N_GB_CHUNK - 1;
    if (!p->loose || !size || end <= g->base || addr >= g->base + g->size) {
        return false;
    }
    uint64_t lo = addr > g->base ? addr - g->base : 0;
    uint64_t hi = end - g->base < g->size ? end - g->base : g->size;
    uint64_t a = (on ? lo + mask : lo) >> O2N_GB_SHIFT;
    uint64_t b = (on ? hi : hi + mask) >> O2N_GB_SHIFT;
    const uint64_t top = g->size >> O2N_GB_SHIFT;
    b = b < top ? b : top;
    bool was = false;
    for (uint64_t i = a; i < b;) {
        const uint64_t in = i % 64, n = b - i < 64 - in ? b - i : 64 - in;
        const uint64_t m = (n == 64 ? ~0ull : (1ull << n) - 1) << in;
        uint64_t *w = &p->loose[i / 64];
        if (on) {
            was |= (__atomic_fetch_or(w, m, __ATOMIC_SEQ_CST) & m) != 0;
        } else if (__atomic_load_n(w, __ATOMIC_SEQ_CST) & m) {
            was |= (__atomic_fetch_and(w, ~m, __ATOMIC_SEQ_CST) & m) != 0;
        }
        i += n;
    }
    __atomic_thread_fence(__ATOMIC_SEQ_CST);
    return was;
}

uint32_t o2n_own_unpack_shared(O2nOwnPack *p, uint64_t idx)
{
    uint32_t *w = o2n_own_ref(p, idx);
    uint32_t r = w ? take(p, w) : 0;
    if (!r) {
        return 0;
    }
    while (__atomic_exchange_n(&p->sh_lock, 1, __ATOMIC_ACQUIRE)) {
        p->ops->wait();
    }
    decode(p, r, p->sh);
    uint32_t rc = fill(p, chunk_at(p, idx), p->sh, p->ops->map);
    __atomic_store_n(&p->sh_lock, 0, __ATOMIC_RELEASE);
    if (rc) {
        count(&p->back_fail);
        __atomic_store_n(w, r, __ATOMIC_RELEASE);
        return rc;
    }
    done(p, idx, w, r, &p->back);
    return 0;
}

uint32_t o2n_own_unpack(O2nOwnPack *p, uint64_t idx)
{
    if (p->sh && o2n_own_is_loose(p, idx)) {
        return o2n_own_unpack_shared(p, idx);
    }
    uint32_t *w = o2n_own_ref(p, idx);
    uint32_t r = w ? take(p, w) : 0;
    if (!r) {
        return 0;
    }
    const uint64_t at = chunk_at(p, idx);
    uint32_t rc = p->ops->map(at, O2N_GB_CHUNK);
    if (rc) {
        count(&p->back_fail);
        __atomic_store_n(w, r, __ATOMIC_RELEASE);
        return rc;
    }
    decode(p, r, (uint8_t *)(uintptr_t)at);
    p->ops->flush(at, O2N_GB_CHUNK); /* the GPU reads memory, not the CPU's cache */
    done(p, idx, w, r, &p->back);
    return 0;
}

uint32_t o2n_own_fault(O2nOwnPack *p, uint64_t idx)
{
    uint32_t *w = o2n_own_ref(p, idx);
    uint32_t r = w ? __atomic_load_n(w, __ATOMIC_ACQUIRE) : 0;
    if (!r) {
        return 1;
    }
    if (r == O2N_OWN_BUSY ||
        !__atomic_compare_exchange_n(w, &r, O2N_OWN_BUSY, false, __ATOMIC_ACQ_REL,
                                     __ATOMIC_ACQUIRE)) {
        return 2;
    }
    decode(p, r, p->ent);
    uint32_t rc = fill(p, chunk_at(p, idx), p->ent, p->ops->map_wait);
    if (rc) {
        if (rc != O2N_OWN_RC_LATER) {
            count(&p->back_fail);
        }
        __atomic_store_n(w, r, __ATOMIC_RELEASE);
        return rc > 1 ? rc : 3;
    }
    __atomic_add_fetch(&p->g->faults, 1, __ATOMIC_RELAXED);
    done(p, idx, w, r, &p->touched);
    return 0;
}

void o2n_own_drop(O2nOwnPack *p, uint64_t idx)
{
    uint32_t *w = o2n_own_ref(p, idx);
    uint32_t r = w ? take(p, w) : 0;
    if (r) {
        p->ops->drop(r);
        __atomic_sub_fetch(&p->now, 1, __ATOMIC_RELAXED);
        count(&p->dropped);
        __atomic_store_n(w, 0, __ATOMIC_RELEASE);
    }
}

void o2n_own_settle(O2nOwnPack *p, uint64_t addr, uint64_t size)
{
    const O2nGiveback *g = p->g;
    uint64_t end = addr + size;
    if (!size || end <= g->base || addr >= g->base + g->size) {
        return;
    }
    uint64_t a = addr > g->base ? (addr - g->base) >> O2N_GB_SHIFT : 0;
    uint64_t b = end - g->base < g->size ? (end - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT
                                         : g->size >> O2N_GB_SHIFT;
    for (uint64_t i = a; i < b; i++) {
        const uint32_t *w = o2n_own_ref(p, i);
        if (!w) {
            i |= O2N_OWN_LEAF - 1; /* nothing packed in this leaf's 64 MiB */
            continue;
        }
        while (__atomic_load_n(w, __ATOMIC_ACQUIRE) == O2N_OWN_BUSY) {
            p->ops->wait();
        }
    }
}
