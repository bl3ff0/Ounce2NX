/* Memory given back from the game's GPU-only pools. See o2n/giveback.h.
   Portable; no libc. */

#include "o2n/giveback.h"

size_t o2n_gb_words(uint64_t size)
{
    return (size_t)(((size >> O2N_GB_SHIFT) + 63) / 64);
}

bool o2n_gb_init(O2nGiveback *g, uint64_t base, uint64_t size, uint64_t *bits)
{
    if (!g || !bits || !size || ((base | size) & (O2N_GB_CHUNK - 1)) || base + size < base) {
        return false;
    }
    g->base = base;
    g->size = size;
    g->bits = bits;
    g->out = g->peak = g->given = g->taken = g->faults = g->reclaimed = 0;
    g->dropped = NULL;
    g->drop_bytes = 0;
    g->packed = NULL;
    g->unpack = NULL;
    g->unpack_drop = NULL;
    return true;
}

static bool bit(const O2nGiveback *g, uint64_t idx)
{
    return (__atomic_load_n(&g->bits[idx / 64], __ATOMIC_ACQUIRE) >> (idx % 64)) & 1;
}

static void set_bits(O2nGiveback *g, uint64_t first, uint64_t n)
{
    for (uint64_t i = first; i < first + n; i++) {
        __atomic_fetch_or(&g->bits[i / 64], 1ull << (i % 64), __ATOMIC_ACQ_REL);
    }
    uint64_t now = __atomic_add_fetch(&g->out, n << O2N_GB_SHIFT, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g->given, n << O2N_GB_SHIFT, __ATOMIC_RELAXED);
    uint64_t peak = __atomic_load_n(&g->peak, __ATOMIC_RELAXED);
    while (now > peak && !__atomic_compare_exchange_n(&g->peak, &peak, now, true,
                                                      __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
}

/* Clears the set bits of [first, first + n); returns the bytes they cover. */
static uint64_t clear_bits(O2nGiveback *g, uint64_t first, uint64_t n)
{
    uint64_t was = 0;
    for (uint64_t i = first; i < first + n; i++) {
        uint64_t m = 1ull << (i % 64);
        was += (__atomic_fetch_and(&g->bits[i / 64], ~m, __ATOMIC_ACQ_REL) & m) != 0;
    }
    uint64_t bytes = was << O2N_GB_SHIFT;
    uint64_t cur = __atomic_load_n(&g->out, __ATOMIC_RELAXED);
    while (!__atomic_compare_exchange_n(&g->out, &cur, cur > bytes ? cur - bytes : 0, true,
                                        __ATOMIC_RELAXED, __ATOMIC_RELAXED)) {
    }
    return bytes;
}

/* Sets or clears the dropped notes of [first, first + n). */
static void note_drops(O2nGiveback *g, uint64_t first, uint64_t n, bool on)
{
    if (!g->dropped) {
        return;
    }
    for (uint64_t i = first; i < first + n; i++) {
        uint64_t m = 1ull << (i % 64);
        if (on) {
            __atomic_fetch_or(&g->dropped[i / 64], m, __ATOMIC_ACQ_REL);
        } else {
            __atomic_fetch_and(&g->dropped[i / 64], ~m, __ATOMIC_ACQ_REL);
        }
    }
}

/* Chunk indexes [*first, *end) of the whole chunks inside [addr, addr + size)
   (inner) or of every chunk it touches (outer), within the covered range.
   False if none. */
static bool span(const O2nGiveback *g, uint64_t addr, uint64_t size, bool outer, uint64_t *first,
                 uint64_t *end)
{
    if (!g || !g->bits || !size) {
        return false;
    }
    uint64_t hi = addr + size < addr ? UINT64_MAX : addr + size;
    uint64_t gend = g->base + g->size;
    uint64_t lo = addr > g->base ? addr : g->base;
    hi = hi < gend ? hi : gend;
    if (lo >= hi) {
        return false;
    }
    uint64_t a, b;
    if (outer) {
        a = (lo - g->base) >> O2N_GB_SHIFT;
        b = (hi - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT;
    } else {
        a = (lo - g->base + O2N_GB_CHUNK - 1) >> O2N_GB_SHIFT;
        b = (hi - g->base) >> O2N_GB_SHIFT;
    }
    if (a >= b) {
        return false;
    }
    *first = a;
    *end = b;
    return true;
}

/* o2n-local (o2n/ownpack.h). Read after the chunk's bit: a set bit with no
   word is a zero chunk, which nobody packs. */
static bool is_packed(const O2nGiveback *g, uint64_t i)
{
    uint32_t (*fn)(uint64_t) = __atomic_load_n(&g->packed, __ATOMIC_ACQUIRE);
    return fn && fn(i);
}

void o2n_gb_mark(O2nGiveback *g, uint64_t idx)
{
    set_bits(g, idx, 1);
    note_drops(g, idx, 1, false);
}

void o2n_gb_unmark(O2nGiveback *g, uint64_t idx, bool undo)
{
    uint64_t n = clear_bits(g, idx, 1);
    if (undo) {
        __atomic_sub_fetch(&g->given, n, __ATOMIC_RELAXED);
    } else {
        __atomic_add_fetch(&g->taken, n, __ATOMIC_RELAXED);
    }
}

uint64_t o2n_gb_lazy(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i) || is_packed(g, i)) {
            return 0;
        }
    }
    note_drops(g, a, b - a, false);
    set_bits(g, a, b - a);
    return (b - a) << O2N_GB_SHIFT;
}

uint64_t o2n_gb_zero_fill(O2nGiveback *g, uint64_t addr, uint64_t size,
                          void (*fill)(void *ctx, uint64_t addr, uint64_t size), void *ctx)
{
    uint64_t a, b, kept = 0, at = addr;
    const uint64_t end = addr + size;
    if (span(g, addr, size, false, &a, &b)) {
        for (uint64_t i = a; i < b; i++) {
            /* The bit before the word, as is_packed asks. */
            if (bit(g, i) && !is_packed(g, i)) {
                const uint64_t c = g->base + (i << O2N_GB_SHIFT);
                if (c > at) {
                    fill(ctx, at, c - at);
                }
                at = c + O2N_GB_CHUNK;
                kept++;
            }
        }
    }
    if (end > at) {
        fill(ctx, at, end - at);
    }
    return kept;
}

uint32_t o2n_gb_unpack(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!g || !__atomic_load_n(&g->packed, __ATOMIC_ACQUIRE) ||
        !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        uint32_t rc = is_packed(g, i) ? g->unpack(i) : 0;
        if (rc) {
            return rc;
        }
    }
    return 0;
}

uint64_t o2n_gb_lose(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!g || !__atomic_load_n(&g->packed, __ATOMIC_ACQUIRE) ||
        !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        if (is_packed(g, i)) {
            g->unpack_drop(i);
            if (bit(g, i)) {
                note_drops(g, i, 1, true);
                n++;
            }
        }
    }
    return n << O2N_GB_SHIFT;
}

bool o2n_gb_is_out(const O2nGiveback *g, uint64_t addr)
{
    uint64_t a, b;
    return span(g, addr, 1, true, &a, &b) && bit(g, a);
}

uint64_t o2n_gb_out(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += bit(g, i);
    }
    return n << O2N_GB_SHIFT;
}

uint64_t o2n_gb_give(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b, given = 0;
    if (!ops || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        bool take = false;
        if (i < b && !bit(g, i)) {
            const void *p = (const void *)(uintptr_t)(g->base + (i << O2N_GB_SHIFT));
            take = ops->all_zero(p, (size_t)O2N_GB_CHUNK) == 1;
        }
        if (take) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t at = g->base + (run << O2N_GB_SHIFT);
            if (ops->unmap(at, n << O2N_GB_SHIFT) == 0) {
                set_bits(g, run, n);
                note_drops(g, run, n, false);
                given += n << O2N_GB_SHIFT;
            }
            n = 0;
        }
    }
    return given;
}

uint64_t o2n_gb_drop(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b, dropped = 0;
    if (!ops || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        if (i < b && is_packed(g, i)) {
            g->unpack_drop(i); /* o2n-local: its data is not needed */
            if (bit(g, i)) {
                note_drops(g, i, 1, true);
            }
        }
        if (i < b && !bit(g, i)) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint64_t bytes = n << O2N_GB_SHIFT;
            set_bits(g, run, n);
            if (ops->unmap(g->base + (run << O2N_GB_SHIFT), bytes) == 0) {
                note_drops(g, run, n, true);
                dropped += bytes;
            } else {
                clear_bits(g, run, n);
                __atomic_sub_fetch(&g->given, bytes, __ATOMIC_RELAXED);
            }
            n = 0;
        }
    }
    __atomic_add_fetch(&g->drop_bytes, dropped, __ATOMIC_RELAXED);
    return dropped;
}

uint64_t o2n_gb_drop_check(const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!g || !g->dropped || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += bit(g, i) && ((__atomic_load_n(&g->dropped[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1);
    }
    return n << O2N_GB_SHIFT;
}

uint32_t o2n_gb_back(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    uint64_t a, b;
    if (!ops || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    uint64_t run = 0, n = 0;
    for (uint64_t i = a; i <= b; i++) {
        /* o2n-local: one that is moving (its bit may be clear still) is
           waited for in unpack. */
        const bool out = i < b && bit(g, i), away = i < b && is_packed(g, i);
        if (out && !away) {
            if (!n) {
                run = i;
            }
            n++;
            continue;
        }
        if (n) {
            uint32_t rc = ops->map(g->base + (run << O2N_GB_SHIFT), n << O2N_GB_SHIFT);
            if (rc) {
                return rc;
            }
            __atomic_add_fetch(&g->taken, clear_bits(g, run, n), __ATOMIC_RELAXED);
            n = 0;
        }
        if (away) {
            uint32_t rc = g->unpack(i);
            if (rc) {
                return rc;
            }
        }
    }
    return 0;
}

O2nReclaimResult o2n_gb_reclaim(O2nGiveback *g, uint64_t addr, uint64_t size,
                                const O2nReclaimOps *ops)
{
    uint64_t a, b;
    if (!ops || !size || ((addr | size) & (O2N_GB_CHUNK - 1)) || addr + size < addr ||
        !span(g, addr, size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != size) {
        return O2N_RECLAIM_BUSY;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i)) {
            return O2N_RECLAIM_BUSY;
        }
    }
    if (!ops->plain(addr, size) || ops->protect(addr, size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    if (ops->all_zero((const void *)(uintptr_t)addr, (size_t)size) != 1) {
        ops->protect(addr, size, true);
        return O2N_RECLAIM_NOT_ZERO;
    }
    set_bits(g, a, b - a);
    if (ops->unmap(addr, size)) {
        clear_bits(g, a, b - a);
        __atomic_sub_fetch(&g->given, size, __ATOMIC_RELAXED);
        ops->protect(addr, size, true);
        return O2N_RECLAIM_FAILED;
    }
    note_drops(g, a, b - a, false);
    __atomic_add_fetch(&g->reclaimed, size, __ATOMIC_RELAXED);
    return O2N_RECLAIM_DONE;
}

uint64_t o2n_gb_forget(O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        if (is_packed(g, i)) {
            g->unpack_drop(i); /* o2n-local */
        }
    }
    note_drops(g, a, b - a, false);
    return clear_bits(g, a, b - a);
}

uint32_t o2n_gb_back_edges(O2nGiveback *g, uint64_t addr, uint64_t size, const O2nGbOps *ops)
{
    const uint64_t mask = O2N_GB_CHUNK - 1;
    uint64_t end = addr + size;
    if (!size || end < addr) {
        return 0;
    }
    uint32_t rc = (addr & mask) ? o2n_gb_back(g, addr, 1, ops) : 0;
    if (!rc && (end & mask)) {
        rc = o2n_gb_back(g, end - 1, 1, ops);
    }
    return rc;
}

/* One word into a lane: the rotate brings high bits down before the
   multiply spreads them up (a multiply alone never moves a difference
   down, so two flips of bit 63 would cancel). */
static inline uint64_t hash_round(uint64_t h, uint64_t w)
{
    h ^= w;
    return ((h << 29) | (h >> 35)) * 0x9E3779B97F4A7C15ull;
}

uint64_t o2n_gb_hash(const void *p, size_t n)
{
    const uint64_t *w = (const uint64_t *)p;
    const uint64_t k = 0x9E3779B97F4A7C15ull;
    uint64_t h0 = 0x243F6A8885A308D3ull, h1 = 0x13198A2E03707344ull, h2 = 0xA4093822299F31D0ull,
             h3 = 0x082EFA98EC4E6C89ull;
    size_t m = n / 8, i = 0;
    for (; i + 4 <= m; i += 4) {
        h0 = hash_round(h0, w[i]);
        h1 = hash_round(h1, w[i + 1]);
        h2 = hash_round(h2, w[i + 2]);
        h3 = hash_round(h3, w[i + 3]);
    }
    for (; i < m; i++) {
        h0 = hash_round(h0, w[i]);
    }
    uint64_t h = h0 ^ ((h1 << 17) | (h1 >> 47)) ^ ((h2 << 31) | (h2 >> 33)) ^
                 ((h3 << 47) | (h3 >> 17)) ^ (uint64_t)n;
    return (h ^ (h >> 29)) * k;
}

uint64_t o2n_gb_hash_fold(uint64_t h, uint64_t chunk)
{
    return hash_round(h + 0x452821E638D01377ull, chunk);
}

uint64_t o2n_gb_hash_run(const void *p, size_t n)
{
    uint64_t h = 0;
    for (size_t off = 0; off < n; off += O2N_GB_CHUNK) {
        size_t m = n - off < O2N_GB_CHUNK ? n - off : O2N_GB_CHUNK;
        h = o2n_gb_hash_fold(h, o2n_gb_hash((const uint8_t *)p + off, m));
    }
    return h;
}

/* Sets or clears the bits of map for the whole chunks of [addr, addr + size). */
static void map_bits(uint64_t *map, const O2nGiveback *g, uint64_t addr, uint64_t size, bool on)
{
    uint64_t a, b;
    if (!map || !span(g, addr, size, false, &a, &b)) {
        return;
    }
    for (uint64_t i = a; i < b; i++) {
        uint64_t m = 1ull << (i % 64);
        if (on) {
            __atomic_fetch_or(&map[i / 64], m, __ATOMIC_ACQ_REL);
        } else {
            __atomic_fetch_and(&map[i / 64], ~m, __ATOMIC_ACQ_REL);
        }
    }
}

static bool map_bit(const uint64_t *map, uint64_t i)
{
    return map && ((__atomic_load_n(&map[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1);
}

static void keep_bits(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size, bool on)
{
    map_bits(k->bits, g, addr, size, on);
}

uint64_t o2n_gb_keep_made_over(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                               uint64_t *lost)
{
    uint64_t a, b, kept = 0, gone = 0;
    if (lost) {
        *lost = 0;
    }
    if (!k || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        bool noted = map_bit(k->bits, i), was_lost = map_bit(k->lost, i);
        kept += noted;
        gone += was_lost && bit(g, i);
        if ((noted || was_lost) && k->reused && !map_bit(k->reused, i)) {
            __atomic_fetch_or(&k->reused[i / 64], 1ull << (i % 64), __ATOMIC_ACQ_REL);
        }
    }
    if (lost) {
        *lost = gone << O2N_GB_SHIFT;
    }
    return kept << O2N_GB_SHIFT;
}

bool o2n_gb_kept_reused(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    uint64_t a, b;
    if (!k || !k->reused || !span(g, addr, size, true, &a, &b)) {
        return false;
    }
    for (uint64_t i = a; i < b; i++) {
        if (map_bit(k->reused, i)) {
            return true;
        }
    }
    return false;
}

bool o2n_gb_is_lost(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr)
{
    uint64_t a, b;
    return k && k->lost && span(g, addr, 1, true, &a, &b) && map_bit(k->lost, a);
}

void o2n_gb_keep_forget(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size)
{
    if (!k) {
        return;
    }
    map_bits(k->reused, g, addr, size, false);
    map_bits(k->lost, g, addr, size, false);
}

uint64_t o2n_gb_kept_check(const O2nGbKeep *k, const O2nGiveback *g, uint64_t addr,
                           uint64_t size)
{
    uint64_t a, b, n = 0;
    if (!k || !k->bits || !span(g, addr, size, true, &a, &b)) {
        return 0;
    }
    for (uint64_t i = a; i < b; i++) {
        n += (__atomic_load_n(&k->bits[i / 64], __ATOMIC_ACQUIRE) >> (i % 64)) & 1;
    }
    return n << O2N_GB_SHIFT;
}

void o2n_gb_keep_remove(O2nGbKeep *k, const O2nGiveback *g, uint32_t i)
{
    if (!k || i >= k->n) {
        return;
    }
    keep_bits(k, g, k->e[i].addr, k->e[i].size, false);
    k->bytes -= k->e[i].size;
    for (uint32_t j = i + 1; j < k->n; j++) {
        k->e[j - 1] = k->e[j];
    }
    k->n--;
}

uint32_t o2n_gb_keep_split(O2nGbKeep *k, const O2nGiveback *g, uint32_t i, const uint64_t *chunk,
                           uint32_t left, bool tried)
{
    if (!k || i >= k->n) {
        return 0;
    }
    const O2nGbKept e = k->e[i];
    const uint32_t n = (uint32_t)(e.size >> O2N_GB_SHIFT);
    uint32_t made = 0;
    o2n_gb_keep_remove(k, g, i);
    for (uint32_t c = 0; c < n;) {
        if (!((left >> c) & 1u)) {
            c++;
            continue;
        }
        uint32_t d = c;
        uint64_t h = 0;
        while (d < n && ((left >> d) & 1u)) {
            h = o2n_gb_hash_fold(h, chunk[d++]);
        }
        if (k->n == O2N_GB_KEEP_MAX) {
            k->pushed += (uint64_t)(d - c) << O2N_GB_SHIFT;
            c = d;
            continue;
        }
        const uint32_t at = i + made;
        for (uint32_t j = k->n; j > at; j--) {
            k->e[j] = k->e[j - 1];
        }
        k->n++;
        k->e[at] = (O2nGbKept){e.addr + ((uint64_t)c << O2N_GB_SHIFT),
                               (uint64_t)(d - c) << O2N_GB_SHIFT, h, e.at, tried};
        keep_bits(k, g, k->e[at].addr, k->e[at].size, true);
        k->bytes += k->e[at].size;
        made++;
        c = d;
    }
    return made;
}

uint64_t o2n_gb_keep(O2nGbKeep *k, const O2nGiveback *g, uint64_t addr, uint64_t size,
                     O2nGbHashFn hash)
{
    uint64_t a, b, kept = 0;
    if (!k || !hash || !span(g, addr, size, false, &a, &b)) {
        return 0;
    }
    uint64_t lo = g->base + (a << O2N_GB_SHIFT), hi = g->base + (b << O2N_GB_SHIFT);
    for (uint32_t i = 0; i < k->n;) {
        const O2nGbKept *e = &k->e[i];
        if (e->addr < hi && lo < e->addr + e->size) {
            o2n_gb_keep_remove(k, g, i);
        } else {
            i++;
        }
    }
    const uint64_t most = O2N_GB_KEEP_RUN >> O2N_GB_SHIFT;
    for (uint64_t i = a; i < b;) {
        if (bit(g, i)) {
            i++;
            continue;
        }
        uint64_t j = i;
        while (j < b && j - i < most && !bit(g, j)) {
            j++;
        }
        if (k->n == O2N_GB_KEEP_MAX) {
            k->pushed += k->e[0].size;
            o2n_gb_keep_remove(k, g, 0);
        }
        uint64_t at = g->base + (i << O2N_GB_SHIFT), bytes = (j - i) << O2N_GB_SHIFT;
        k->e[k->n++] = (O2nGbKept){at, bytes, hash((const void *)(uintptr_t)at, (size_t)bytes),
                                   k->now, false};
        keep_bits(k, g, at, bytes, true);
        k->bytes += bytes;
        kept += bytes;
        i = j;
    }
    return kept;
}

O2nReclaimResult o2n_gb_reclaim_kept(O2nGbKeep *k, O2nGiveback *g, const O2nGbKept *e,
                                     const O2nReclaimOps *ops, O2nGbHashFn hash)
{
    uint64_t a, b;
    if (!ops || !hash || !e || !e->size || ((e->addr | e->size) & (O2N_GB_CHUNK - 1)) ||
        !span(g, e->addr, e->size, false, &a, &b) || ((b - a) << O2N_GB_SHIFT) != e->size) {
        return O2N_RECLAIM_BUSY;
    }
    for (uint64_t i = a; i < b; i++) {
        if (bit(g, i)) {
            return O2N_RECLAIM_BUSY;
        }
    }
    if (!ops->plain(e->addr, e->size) || ops->protect(e->addr, e->size, false)) {
        return O2N_RECLAIM_BUSY;
    }
    if (hash((const void *)(uintptr_t)e->addr, (size_t)e->size) != e->hash) {
        ops->protect(e->addr, e->size, true);
        return O2N_RECLAIM_NOT_ZERO;
    }
    set_bits(g, a, b - a);
    if (ops->unmap(e->addr, e->size)) {
        clear_bits(g, a, b - a);
        __atomic_sub_fetch(&g->given, e->size, __ATOMIC_RELAXED);
        ops->protect(e->addr, e->size, true);
        return O2N_RECLAIM_FAILED;
    }
    if (k) {
        map_bits(k->lost, g, e->addr, e->size, true);
    }
    return O2N_RECLAIM_DONE;
}
