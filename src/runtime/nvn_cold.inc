/*
 * o2n-local: cold pools. Part of nvn_dk.c (included there, for its statics).
 *
 * A game loads the textures of its menus and levels into GPU-only pools of
 * memory it maps itself and makes the textures at once, shown or not. A GPU
 * memory block over a pool keeps that memory for good: the kernel lets none
 * go that a device maps, so it can neither be given back nor be kept
 * compressed (o2n/ownpack.h).
 *
 * Such a pool gets a unit instead of blocks: a sparse GPU range as large as
 * the pool, its textures' images pointed into it, and the list of the pool's
 * whole GPU pages they lie in (o2n/cold.h). The pages are mapped when the
 * replay reaches a command that binds or copies one of the textures (warm),
 * and unmapped once none has been used for some seconds and memory is short
 * (cool). While they are not, the pool counts as unused again, and passes
 * keep it compressed. Commands name textures by the ids they are registered
 * at: g_nvn_cold_ids has the ids such a texture was ever registered at, so
 * that every other bind costs one test.
 *
 * What becomes a unit: pools whose first texture has one level only, which
 * are the images of menus and maps: a game keeps them loaded for a moment when
 * they are shown, and they compress to a quarter. A level's own textures have
 * smaller levels, are drawn as long as they are loaded and hardly compress.
 *
 * Reading a page of the range that is not mapped gives zero (sparse), no
 * fault. A fixed mapping takes whole GPU pages only, so a pool that ends
 * inside one gets a copy of its last bytes in a page of the runtime's own
 * while it is mapped (tail). Service thread only, but for what says so.
 */
#include "o2n/cold.h"

#define COLD_POOL_MIN (256ull << 10)
#define COLD_POOL_MAX 0xFFFF0000ull
#define COLD_LOOK 30u                       /* presents from one look for unused units to the next */
#define COLD_FREE (768ull << 20)            /* more free memory than this: they stay mapped */
#define COLD_TIGHT (128ull << 20)           /* less than this: they go sooner */
#define COLD_IDLE_NS (5000ull * 1000000ull) /* unused this long, and this many presents */
#define COLD_IDLE_PRESENTS 150u
#define COLD_TIGHT_NS (1000ull * 1000000ull)
#define COLD_TIGHT_PRESENTS 30u
/* A round waits for the GPU: it is worth this much memory; with less free than
   COLD_LOW, already COLD_BATCH_LOW. */
#define COLD_BATCH (32ull << 20)
#define COLD_BATCH_LOW (8ull << 20)
#define COLD_LOW (384ull << 20)
#define COLD_LATE_NS (10000ull * 1000000ull)  /* or takes what has been due for this long */
#define COLD_ROUND_NS (8ull * 1000000ull)     /* unmapping in one round */
#define COLD_QUEUES_NS (100ll * 1000000ll)    /* the longest wait for the queues */
#define COLD_GONE_NS (300ull * 1000000ull)    /* when a pool goes, others unused this long do too */
#define COLD_GONE_PRESENTS 10u
#define COLD_JOBS_NS 500000ull                /* the driver's own cleaning up after them */
#define COLD_RETRY_NS (250ull * 1000000ull)   /* after a warm-up without memory */
#define COLD_FAILED_NS (2000ull * 1000000ull) /* others then do not wait for memory either */
#define COLD_TRIES 20u                        /* waits of 5 ms */
#define COLD_SEEN 1024u

typedef struct NvnCold {
    O2nCold r;
    uint32_t slot, idx; /* its pool, its place in g_cold.unit */
    bool hot;           /* mapped (but for what is missing) */
    bool missing;       /* a part has no mapping: no memory for it */
    bool tail;          /* a texture lies in the pool's last page, which the pool ends inside */
    bool keep;          /* the game draws into a texture of it: it stays mapped */
    bool wrote;         /* the GPU may have written into it since it was mapped */
    uint8_t *tail_buf;  /* that page's copy, while it is mapped */
    void *tail_map;
    uint32_t mark;      /* g_cold.mark: a queue has a texture of it bound */
    uint64_t used_at, used_present, retry_at;
} NvnCold;

uint64_t g_nvn_cold_ids[NVN_REG_IDS / 64]; /* game threads set bits (nvn.c register_tex) */
uint32_t g_nvn_cold_regs;                  /* such registrations so far */
uint8_t g_nvn_cold_test;                   /* the self-test's verdict (nvn_priv.h) */

/* Why the first texture of a pool that could be a unit makes none of it. */
enum { COLD_NO_LAYOUT, COLD_NO_FLAGS, COLD_NO_FILE, COLD_NO_LEVELS, COLD_NO_ROOM, COLD_NO_N };

static struct {
    bool want; /* gpu_cold_pools */
    NvnCold **unit;
    uint32_t n, cap;
    NvnQueueHost *q; /* the queue whose list is being replayed, or NULL */
    uint32_t mark, regs;
    uint64_t epoch, presents, next; /* next: the present of the next look */
    uint64_t done;     /* the lists sent when the queues were last done, + 1 */
    uint32_t in_vain;  /* waits for them in a row that ended too late */
    uint64_t failed_at;
    uint64_t seen[COLD_SEEN]; /* ids looked up in this epoch */
    uint32_t qregs[NVN_MAX_QUEUES];
    uint64_t tail_used[(O2N_COLD_TAILS + 63) / 64];
    uint32_t tails; /* units that need a copy of their last page while mapped */
    /* Counters (relaxed: the status line). */
    uint32_t hot, warmed, cooled, rounds, failed, gave_up, no[COLD_NO_N];
    uint64_t no_bytes;
    uint64_t bytes, hot_bytes, warm_ns, warm_max, idle_max, unmap_max;
} g_cold = {.want = true};

#define COLD_ADD(f, v) __atomic_add_fetch(&g_cold.f, (v), __ATOMIC_RELAXED)
#define COLD_MAX(f, v)                                                                             \
    do {                                                                                           \
        if ((v) > g_cold.f) {                                                                      \
            __atomic_store_n(&g_cold.f, (v), __ATOMIC_RELAXED);                                    \
        }                                                                                          \
    } while (0)

static bool idle_unused(const NvnPoolHost *h);
static void queue_flush(DkQueue dq);
static bool cold_round(uint64_t age, uint64_t presents, const NvnCold *not);
static uint32_t g_texel_inval;

void o2n_nvn_set_cold_pools(bool on)
{
    g_cold.want = on;
}

bool o2n_nvn_cold_wanted(void)
{
    return g_cold.want && g_gpu_pools_on && o2n_zown_on() && o2n_nvn_own_images();
}

static bool cold_on(void)
{
    return (__atomic_load_n(&g_nvn_cold_test, __ATOMIC_ACQUIRE) & 1) && o2n_nvn_cold_wanted();
}

/* --- the copy of a pool's last page ------------------------------------------- */

/* In the runtime's side range, mapped while in use. */
static uint8_t *cold_tail_get(uint32_t tries, uint32_t *rc)
{
    const uint64_t side = g_o2n_gate.lazy_side;
    *rc = k_fail;
    for (uint32_t i = 0; side && i < O2N_COLD_TAILS; i++) {
        if (g_cold.tail_used[i / 64] >> (i % 64) & 1) {
            continue;
        }
        const uint64_t a = side + O2N_COLD_TAILS_OFF + i * O2N_COLD_PAGE;
        uint32_t t = 0;
        while ((*rc = o2n_commit_svc_map(a, O2N_COLD_PAGE)) && o2n_commit_rc_waits(*rc) &&
               t < tries) {
            t += o2n_commit_oom_wait(&g_o2n_commit);
        }
        if (*rc) {
            return NULL;
        }
        g_cold.tail_used[i / 64] |= 1ull << (i % 64);
        return (uint8_t *)(uintptr_t)a;
    }
    return NULL;
}

static void cold_tail_put(uint8_t *p)
{
    const uint64_t a = (uint64_t)(uintptr_t)p;
    const uint32_t i = (uint32_t)((a - g_o2n_gate.lazy_side - O2N_COLD_TAILS_OFF) / O2N_COLD_PAGE);
    const uint32_t rc = o2n_commit_svc_unmap(a, O2N_COLD_PAGE);
    if (rc) {
        static uint32_t told;
        if (told++ < 8) {
            O2N_ERR("NVN: cold pools: a page of the runtime's own at 0x%lx does not go (0x%x); it "
                    "stays taken",
                    (unsigned long)a, rc);
        }
        g_cold.tails++; /* one unit less has a place (cold_takes) */
        return;
    }
    g_cold.tail_used[i / 64] &= ~(1ull << (i % 64));
}

/* The copy's 512-byte units (block-linear textures start and end on them) as
   the CPU filled them, one sum each, at the end of the page: a pool's size is a
   multiple of 4 KiB, so it never reaches there. A unit whose sum is another
   later was written by the GPU (a copy into a texture). Only such units may go
   back into the pool's memory: the game may have put other data around them. */
#define COLD_UNIT 512u
static uint64_t *cold_sums(uint8_t *b)
{
    return (uint64_t *)(void *)(b + O2N_COLD_PAGE - O2N_COLD_PAGE / COLD_UNIT * 8);
}

static uint64_t cold_sum(const uint8_t *p)
{
    uint64_t h = 0x9E3779B97F4A7C15ull, w;
    for (uint32_t i = 0; i < COLD_UNIT; i += 8) {
        memcpy(&w, p + i, 8);
        h = (h ^ w) * 0x9FB21C651E98DF25ull;
        h ^= h >> 32;
    }
    return h;
}

/* The n bytes at the start of the copy b, from the pool's memory at p. */
static void cold_tail_fill(uint8_t *b, const uint8_t *p, uint64_t n)
{
    memcpy(b, p, n);
    for (uint64_t i = 0; i < n; i += COLD_UNIT) {
        cold_sums(b)[i / COLD_UNIT] = cold_sum(b + i);
    }
}

/* What the GPU wrote into the copy goes into the pool's memory. */
static void cold_tail_back(uint32_t slot, uint8_t *b, uint8_t *p, uint64_t n)
{
    static uint32_t told;
    uint32_t units = 0;
    armDCacheFlush(b, n);
    for (uint64_t i = 0; i < n; i += COLD_UNIT) {
        if (cold_sum(b + i) != cold_sums(b)[i / COLD_UNIT]) {
            memcpy(p + i, b + i, COLD_UNIT);
            armDCacheFlush(p + i, COLD_UNIT);
            units++;
        }
    }
    if (units && told++ < 4) {
        O2N_INFO("NVN: memory pool %u: the GPU wrote %u bytes into its last page; written back",
                 slot, units * COLD_UNIT);
    }
}

/* --- warm and cool ------------------------------------------------------------ */

/* Every queue has done what was sent to it. false: not in time (a queue may
   stand at a fence that only a later list signals). */
static bool cold_queues_done(void)
{
    static DkFence f[NVN_MAX_QUEUES];
    const uint64_t sent = submits_all();
    if (sent + 1 == g_cold.done) {
        return true; /* no list since the last time */
    }
    const u64 t0 = armGetSystemTick();
    uint32_t qs = 0;
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        DkQueue q = g_nvn.queues[i].q;
        if (q && !dkQueueIsInErrorState(q)) {
            dkQueueSignalFence(q, &f[i], true);
            queue_flush(q);
            qs |= 1u << i;
        }
    }
    bool ok = true;
    for (uint32_t i = 0; i < NVN_MAX_QUEUES && ok; i++) {
        const int64_t left = COLD_QUEUES_NS - (int64_t)armTicksToNs(armGetSystemTick() - t0);
        ok = !(qs >> i & 1) || dkFenceWait(&f[i], left > 0 ? left : 0) == DkResult_Success;
    }
    if (ok) {
        g_cold.done = sent + 1;
        /* The driver drops a done job's hold on the mappings a moment later;
           an unmap that comes before it sleeps for far longer. */
        svcSleepThread(COLD_JOBS_NS);
    }
    const uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    COLD_MAX(idle_max, ns);
    return ok;
}

/* The data of [off, off + size) of pool h is in its memory: chunks kept
   compressed or given back come back first. zoff is set already. */
static uint32_t cold_back(const NvnPoolHost *h, uint64_t off, uint64_t size, uint32_t tries)
{
    const uint64_t a = (uint64_t)(uintptr_t)h->cpu + off;
    o2n_zown_settle(a, size);
    return gb_need(a, size) ? gb_back_wait(a, size, tries) : 0;
}

/* The driver refused memory of a unit: what the kernel says of it. */
extern uint32_t g_o2n_cold_step;
static void cold_refused(const NvnCold *u, const NvnPoolHost *h, uint64_t lo, uint64_t hi,
                         uint32_t rc)
{
    static uint32_t told;
    if (o2n_commit_rc_waits(rc) || told >= 24) {
        return;
    }
    told++;
    O2N_INFO("NVN: cold pool %u (%p, 0x%lx bytes, GPU 0x%lx): the driver refused 0x%lx..0x%lx "
             "(step %u, 0x%x); %u runs",
             u->slot, (void *)h->cpu, (unsigned long)h->size, (unsigned long)h->cold_gpu,
             (unsigned long)lo, (unsigned long)hi, g_o2n_cold_step, rc, u->r.n);
    for (uint32_t i = 0; i < u->r.n && i < 12; i++) {
        O2N_INFO("NVN:   run 0x%lx..0x%lx %s", (unsigned long)u->r.run[i].lo,
                 (unsigned long)u->r.run[i].hi, u->r.run[i].map ? "mapped" : "-");
    }
    uint64_t at = (uint64_t)(uintptr_t)h->cpu + lo;
    const uint64_t end = (uint64_t)(uintptr_t)h->cpu + hi;
    for (uint32_t i = 0; at < end && i < 24; i++) {
        MemoryInfo mi;
        u32 pi;
        if (R_FAILED(svcQueryMemory(&mi, &pi, at))) {
            break;
        }
        const uint64_t e = mi.addr + mi.size;
        O2N_INFO("NVN:   0x%lx..0x%lx type 0x%x attr 0x%x perm 0x%x device %u ipc %u, given back "
                 "0x%lx bytes",
                 (unsigned long)mi.addr, (unsigned long)e, mi.type, mi.attr, mi.perm,
                 mi.device_refcount, mi.ipc_refcount,
                 (unsigned long)gb_need(at, (e < end ? e : end) - at));
        at = e;
    }
}

/* Maps what of the unit has no mapping. */
static uint32_t cold_fill(NvnCold *u, NvnPoolHost *h, uint32_t tries)
{
    uint32_t rc = 0;
    for (uint32_t i = 0; i < u->r.n; i++) {
        O2nColdRun *r = &u->r.run[i];
        if (r->map) {
            continue;
        }
        rc = cold_back(h, r->lo, r->hi - r->lo, tries);
        if (rc) {
            return rc;
        }
        r->map = o2n_nvn_cold_map(h->cpu + r->lo, r->hi - r->lo, h->cold_gpu + r->lo, &rc);
        if (!r->map) {
            cold_refused(u, h, r->lo, r->hi, rc);
            return rc;
        }
        COLD_ADD(hot_bytes, r->hi - r->lo);
    }
    if (u->tail && !u->tail_map) {
        const uint64_t lo = h->size & ~(O2N_COLD_PAGE - 1);
        rc = cold_back(h, lo, h->size - lo, tries);
        uint8_t *b = rc ? NULL : cold_tail_get(tries, &rc);
        if (!b) {
            return rc;
        }
        cold_tail_fill(b, h->cpu + lo, h->size - lo);
        u->tail_map = o2n_nvn_cold_map(b, O2N_COLD_PAGE, h->cold_gpu + lo, &rc);
        if (!u->tail_map) {
            O2N_INFO("NVN: cold pool %u: its last page's copy at %p", u->slot, (void *)b);
            cold_refused(u, h, lo, h->size, rc);
            cold_tail_put(b);
            return rc;
        }
        u->tail_buf = b;
        COLD_ADD(hot_bytes, O2N_COLD_PAGE);
    }
    return 0;
}

/* The unit's textures are about to be used. What finds no memory reads zero
   and is tried again. */
static bool cold_warm(NvnCold *u)
{
    NvnPoolHost *h = &g_nvn.pools[u->slot - 1];
    const u64 t0 = armGetSystemTick();
    if (u->retry_at && t0 < u->retry_at) {
        return false;
    }
    /* Before a chunk's state is read: no pass packs this pool's memory now,
       through whatever pool. */
    __atomic_store_n(&h->cold_hot, 1, __ATOMIC_SEQ_CST);
    o2n_nvn_idle_end(h);
    const bool wait =
        !g_cold.failed_at || armTicksToNs(t0 - g_cold.failed_at) >= COLD_FAILED_NS;
    if (!u->hot) {
        u->hot = true;
        COLD_ADD(hot, 1);
        COLD_ADD(warmed, 1);
    }
    const uint32_t rc = cold_fill(u, h, wait ? COLD_TRIES : 1);
    /* The texture caches may hold zeros read there before. */
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        g_texel_inval |= g_nvn.queues[i].q ? 1u << i : 0;
    }
    if (g_cold.q) {
        dkCmdBufBarrier(g_cold.q->cb, DkBarrier_None, DkInvalidateFlags_Image);
    }
    const u64 t1 = armGetSystemTick();
    const uint64_t ns = armTicksToNs(t1 - t0);
    COLD_ADD(warm_ns, ns);
    COLD_MAX(warm_max, ns);
    u->missing = rc != 0;
    u->retry_at = 0;
    if (rc) {
        u->retry_at = t1 + armNsToTicks(COLD_RETRY_NS);
        g_cold.failed_at = t1;
        g_cold.next = 0; /* what is unused goes at the next present */
        const uint32_t n = COLD_ADD(failed, 1);
        if (n <= 16 || !(n & (n - 1))) {
            O2N_ERR("NVN: memory pool %u: its textures (%lu KiB) are needed again, and part of "
                    "them could not be mapped (0x%x, %lu ms): that part reads zero until it can "
                    "(%u times so far)",
                    u->slot, (unsigned long)(o2n_cold_bytes(&u->r, false) >> 10), rc,
                    (unsigned long)(ns / 1000000), n);
        }
    }
    return !rc;
}

/* Pool h counts as unused from now on, as a new one does (o2n/ownpack.h). */
static void cold_rest(NvnPoolHost *h)
{
    if (h->cold->hot || !idle_unused(h)) {
        return;
    }
    h->ztick = armGetSystemTick();
    h->zcur = 0;
    h->zlap = 0;
    __atomic_add_fetch(&h->zgen, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&h->zoff, 0, __ATOMIC_SEQ_CST);
}

/* Takes the unit's mappings away. The queues are done (or a mapping waits for
   them itself). */
static void cold_cool(NvnCold *u)
{
    NvnPoolHost *h = &g_nvn.pools[u->slot - 1];
    for (uint32_t i = 0; i < u->r.n; i++) {
        O2nColdRun *r = &u->r.run[i];
        if (r->map) {
            o2n_nvn_cold_unmap(r->map, h->cold_gpu + r->lo);
            r->map = NULL;
            COLD_ADD(hot_bytes, -(r->hi - r->lo));
            if (u->wrote) {
                /* What packs it reads it through the CPU's caches: no line from
                   before the GPU wrote may be left there. */
                armDCacheFlush(h->cpu + r->lo, r->hi - r->lo);
            }
        }
    }
    if (u->tail_map) {
        const uint64_t lo = h->size & ~(O2N_COLD_PAGE - 1), n = h->size - lo;
        o2n_nvn_cold_unmap(u->tail_map, h->cold_gpu + lo);
        u->tail_map = NULL;
        COLD_ADD(hot_bytes, -O2N_COLD_PAGE);
        cold_tail_back(u->slot, u->tail_buf, h->cpu + lo, n);
        cold_tail_put(u->tail_buf);
        u->tail_buf = NULL;
    }
    if (u->hot) {
        COLD_ADD(hot, -1);
        COLD_ADD(cooled, 1);
    }
    u->hot = u->missing = u->wrote = false;
    u->retry_at = 0;
    g_cold.epoch++; /* ids are looked up again */
    o2n_cold_join(&u->r);
    __atomic_store_n(&h->cold_hot, 0, __ATOMIC_SEQ_CST);
}

/* --- textures ----------------------------------------------------------------- */

/* Whether pool ph could get a unit: GPU-only memory the game maps itself that
   nothing uses yet. */
static bool cold_fits(const NvnPoolHost *ph)
{
    const uint64_t a = (uint64_t)(uintptr_t)ph->cpu, off = a - g_o2n_gb.base;
    return ph->flags == (NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED) && a &&
           !((a | ph->size) & 0xFFF) && ph->size >= COLD_POOL_MIN && ph->size <= COLD_POOL_MAX &&
           off < g_o2n_gb.size && ph->size <= g_o2n_gb.size - off &&
           !o2n_commit_inside(&g_o2n_commit, a) && idle_unused(ph) &&
           ph->late_in != __atomic_load_n(&ph->serial, __ATOMIC_ACQUIRE) + 1;
}

/* Whether the pool's last page is no whole one, so that it needs a copy. */
static bool cold_partial(const NvnPoolHost *ph)
{
    return (ph->size & (O2N_COLD_PAGE - 1)) != 0;
}

/* Whether texture t (image layout il) goes into pool ph's unit: data the game
   loaded, which the GPU reads and nothing else touches. (NVN_TEX_IMAGE says a
   shader may write it: a game's loader sets it on every texture it makes. What
   does write one binds it, see cold_bind.) */
static bool cold_takes(const NvnPoolHost *ph, const NvnTex *t, const DkImageLayout *il,
                       uint64_t ioff)
{
    uint32_t bw = 1, bh = 1, why;
    if (!cold_on() || (!ph->cold && !cold_fits(ph))) {
        return false;
    }
    o2n_nvn_block_size(t->format, &bw, &bh);
    if (t->target == NVN_TARGET_BUFFER || t->samples > 1 || (ioff & 0x1FF) ||
        !o2n_nvn_cold_layout(il)) {
        why = COLD_NO_LAYOUT;
    } else if (t->flags & (NVN_TEX_DISPLAY | NVN_TEX_VIDEO_DECODE | NVN_TEX_COMPRESSIBLE |
                           NVN_TEX_LINEAR | NVN_TEX_SPARSE | NVN_TEX_LINEAR_RENDER_TARGET)) {
        why = COLD_NO_FLAGS;
    } else if (!t->has_layout && bw == 1 && bh == 1) {
        why = COLD_NO_FILE;
    } else if (ph->cold) {
        return true;
    } else if (t->levels > 1) {
        why = COLD_NO_LEVELS;
    } else if (cold_partial(ph) && g_cold.tails >= O2N_COLD_TAILS) {
        why = COLD_NO_ROOM; /* a unit's copy always finds a place */
    } else {
        return true;
    }
    if (!ph->cold) {
        COLD_ADD(no[why], 1);
        COLD_ADD(no_bytes, ph->size);
    }
    return false;
}

static NvnCold *cold_unit(uint32_t slot, NvnPoolHost *ph)
{
    if (ph->cold) {
        return ph->cold;
    }
    if (g_cold.n == g_cold.cap) {
        const uint32_t cap = g_cold.cap ? g_cold.cap * 2 : 256;
        NvnCold **p = realloc(g_cold.unit, cap * sizeof(*p));
        if (!p) {
            return NULL;
        }
        g_cold.unit = p;
        g_cold.cap = cap;
    }
    const uint64_t span = (ph->size + O2N_COLD_PAGE - 1) & ~(O2N_COLD_PAGE - 1);
    NvnCold *u = calloc(1, sizeof(*u));
    const uint64_t gpu = u ? o2n_nvn_cold_range(span) : 0;
    if (!gpu) {
        free(u);
        return NULL;
    }
    u->slot = slot;
    u->idx = g_cold.n;
    u->used_at = armGetSystemTick();
    u->used_present = g_cold.presents;
    g_cold.unit[g_cold.n] = u;
    __atomic_store_n(&g_cold.n, g_cold.n + 1, __ATOMIC_RELAXED);
    g_cold.tails += cold_partial(ph);
    o2n_nvn_space_note(O2N_SPACE_XGENERIC, slot, gpu, span);
    ph->cold = u;
    ph->cold_span = span;
    __atomic_store_n(&ph->cold_gpu, gpu, __ATOMIC_RELEASE); /* its finalize calls pool_block */
    return u;
}

/* Texture h at ioff of its pool, isize bytes. false: it gets a block. */
static bool cold_tex(NvnTexHost *h, NvnPoolHost *ph, const DkImageLayout *il, uint64_t ioff,
                     uint64_t isize)
{
    NvnCold *u = cold_unit(h->pool, ph);
    const uint64_t had = u ? o2n_cold_bytes(&u->r, false) : 0;
    uint64_t lo;
    if (!u || !o2n_nvn_cold_image(&h->img, il, ph->cold_gpu + ioff) ||
        !o2n_cold_add(&u->r, ioff, isize, ph->size)) {
        return false;
    }
    COLD_ADD(bytes, o2n_cold_bytes(&u->r, false) - had);
    if (!u->tail && o2n_cold_tail(ioff, isize, ph->size, &lo)) {
        u->tail = true;
        u->missing = u->hot;
    }
    u->missing |= u->hot && o2n_cold_bytes(&u->r, true) != o2n_cold_bytes(&u->r, false);
    /* Its data in the last page, converted a moment ago (nvn.c nocpu_convert),
       goes into the copy the GPU reads. */
    o2n_nvn_cold_written(h->pool, ph->cpu + ioff, isize);
    h->cold = 1;
    if (u->missing) {
        (void)cold_warm(u); /* its pool is in use: the new part too */
    }
    return true;
}

/* Whether the unit's mappings may cover [a, a + n) of the memory. */
static bool cold_covers(const NvnPoolHost *h, uint64_t a, uint64_t n)
{
    const uint64_t base = (uint64_t)(uintptr_t)h->cpu;
    const uint64_t lo = a > base ? a - base : 0, hi = a + n > base ? a + n - base : 0;
    return hi > lo && (o2n_cold_hit(&h->cold->r, lo, hi) ||
                       (h->cold->tail && hi > (h->size & ~(O2N_COLD_PAGE - 1))));
}

void o2n_nvn_cold_written(uint32_t slot, const uint8_t *p, uint64_t n)
{
    const NvnPoolHost *h = &g_nvn.pools[slot - 1];
    const NvnCold *u = h->cold;
    if (!u || !u->tail_buf) {
        return;
    }
    const uint64_t tail = h->size & ~(O2N_COLD_PAGE - 1);
    uint8_t *m = h->cpu + tail, *b = u->tail_buf;
    uint64_t lo = (uint64_t)(p - h->cpu), hi = lo + n;
    lo = lo > tail ? lo - tail : 0;
    hi = (hi < h->size ? hi : h->size) > tail ? (hi < h->size ? hi : h->size) - tail : 0;
    for (uint64_t i = lo & ~(uint64_t)(COLD_UNIT - 1); i < hi; i += COLD_UNIT) {
        armDCacheFlush(b + i, COLD_UNIT);
        if (cold_sum(b + i) != cold_sums(b)[i / COLD_UNIT]) {
            /* What the GPU wrote around the new bytes stays. */
            const uint64_t e = i + COLD_UNIT;
            memcpy(m + i, b + i, lo > i ? lo - i : 0);
            if (hi < e) {
                memcpy(m + hi, b + hi, e - hi);
            }
        }
        memcpy(b + i, m + i, COLD_UNIT);
        cold_sums(b)[i / COLD_UNIT] = cold_sum(b + i);
        armDCacheFlush(b + i, COLD_UNIT);
    }
}

static void cold_destroy(NvnPoolHost *h)
{
    NvnCold *u = h->cold;
    if (!u) {
        return;
    }
    if (u->hot) {
        const bool idle = submits_all() + 1 == g_cold.done;
        if (cold_queues_done() && !idle) {
            /* When a scene goes, its other pools come next: they need not wait
               for the queues one by one. */
            (void)cold_round(COLD_GONE_NS, COLD_GONE_PRESENTS, u);
        }
        cold_cool(u);
    }
    o2n_nvn_cold_range_free(h->cold_gpu, h->cold_span);
    /* Another block may get these addresses. */
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        g_texel_inval |= g_nvn.queues[i].q ? 1u << i : 0;
    }
    COLD_ADD(bytes, -o2n_cold_bytes(&u->r, false));
    NvnCold *last = g_cold.unit[g_cold.n - 1];
    g_cold.unit[u->idx] = last;
    last->idx = u->idx;
    __atomic_store_n(&g_cold.n, g_cold.n - 1, __ATOMIC_RELAXED);
    g_cold.tails -= cold_partial(h);
    o2n_cold_free(&u->r);
    free(u);
    g_cold.epoch++;
    h->cold = NULL;
    h->cold_span = 0;
    __atomic_store_n(&h->cold_gpu, 0, __ATOMIC_RELEASE);
}

/* --- uses --------------------------------------------------------------------- */

static NvnCold *cold_of_tex(const NvnTexHost *t)
{
    return t && t->used && t->ok && t->cold && t->pool && t->pool <= NVN_MAX_POOLS
               ? g_nvn.pools[t->pool - 1].cold
               : NULL;
}

/* The unit of the texture registered at an id, or NULL. */
static NvnCold *cold_of_id(uint32_t id, bool image)
{
    if (!(__atomic_load_n(&g_nvn_cold_ids[id / 64], __ATOMIC_RELAXED) >> (id % 64) & 1)) {
        return NULL;
    }
    const NvnRegEntry *e = image ? nvn_reg_find_image(id) : nvn_reg_find(false, id);
    return cold_of_tex(e ? nvn_tex_host(__atomic_load_n(&e->slot, __ATOMIC_ACQUIRE)) : NULL);
}

/* Texture t (or NULL) is bound as a render target: any draw from now on may write
   it, and no bind says when the last one has. */
static void cold_keep(const NvnTexHost *t)
{
    NvnCold *u = t && t->cold ? cold_of_tex(t) : NULL;
    if (u) {
        u->keep = u->wrote = true;
    }
}

static bool late_bind(uint32_t id, bool image); /* nvn_late.inc */

static bool cold_use(NvnCold *u)
{
    u->used_present = g_cold.presents;
    u->used_at = armGetSystemTick();
    return (u->hot && !u->missing) || cold_warm(u);
}

/* The replay binds a handle: each id is looked up once a present. */
static inline void cold_bind(uint64_t handle, bool image)
{
    const uint32_t id = (uint32_t)handle & (NVN_REG_IDS - 1);
    if (!(__atomic_load_n(&g_nvn_cold_ids[id / 64], __ATOMIC_RELAXED) >> (id % 64) & 1)) {
        return;
    }
    const uint64_t key = g_cold.epoch << 21 | (image ? NVN_REG_IDS : 0) | id;
    uint64_t *seen = &g_cold.seen[(id ^ id >> 10) % COLD_SEEN];
    if (*seen == key) {
        return;
    }
    const bool late = late_bind(id, image); /* nvn_late.inc */
    NvnCold *u = cold_of_id(id, image);
    if (u && image) {
        u->wrote = true;
    }
    if ((!u || cold_use(u)) && late) {
        *seen = key;
    }
}

/* Every handle queue q has bound now: the next draw may use it without a new
   bind. */
static void cold_bound(const NvnQueueHost *q, void (*fn)(uint64_t handle, bool image))
{
    const NvnReplayState *rs = &q->rs;
    for (uint32_t s = 0; s < NVN_STAGES; s++) {
        for (uint32_t i = 0; i < 32; i++) {
            if (rs->tex[s][i]) {
                fn(rs->tex[s][i], false);
            }
        }
        for (uint32_t i = 0; i < 8; i++) {
            if (rs->img[s][i]) {
                fn(rs->img[s][i], true);
            }
        }
        for (uint32_t i = 0; i < O2N_PACK_C2_SEP_SLOTS; i++) {
            if (rs->septex[s][i]) {
                fn(rs->septex[s][i], false);
            }
        }
    }
}

static void cold_bind_fn(uint64_t handle, bool image)
{
    cold_bind(handle, image);
}

static void cold_mark_fn(uint64_t handle, bool image)
{
    NvnCold *u = cold_of_id((uint32_t)handle & (NVN_REG_IDS - 1), image);
    if (u) {
        u->mark = g_cold.mark;
    }
}

/* A list of queue slot is about to be replayed. */
static void cold_submit(uint32_t slot)
{
    g_cold.q = &g_nvn.queues[slot - 1];
    const uint32_t regs = __atomic_load_n(&g_nvn_cold_regs, __ATOMIC_ACQUIRE);
    if (!regs) {
        return;
    }
    if (regs != g_cold.regs) {
        g_cold.regs = regs;
        g_cold.epoch++; /* an id may name another texture now */
    }
    if (g_cold.qregs[slot - 1] != regs) {
        g_cold.qregs[slot - 1] = regs;
        cold_bound(&g_nvn.queues[slot - 1], cold_bind_fn); /* one bound before, too */
    }
}

/* Whether unit u has not been used for age ns and presents presents (after
   cold_marks). */
static bool cold_due(const NvnCold *u, uint64_t now, uint64_t age, uint64_t presents)
{
    return u->hot && !u->keep && u->mark != g_cold.mark && armTicksToNs(now - u->used_at) >= age &&
           g_cold.presents - u->used_present >= presents &&
           idle_unused(&g_nvn.pools[u->slot - 1]);
}

/* Units a queue has a texture of bound are in use: any draw may read it. */
static void cold_marks(uint64_t now)
{
    g_cold.mark++;
    for (uint32_t i = 0; i < NVN_MAX_QUEUES; i++) {
        if (g_nvn.queues[i].q) {
            cold_bound(&g_nvn.queues[i], cold_mark_fn);
        }
    }
    for (uint32_t i = 0; i < g_cold.n; i++) {
        NvnCold *u = g_cold.unit[i];
        if (u->mark == g_cold.mark) {
            u->used_at = now;
            u->used_present = g_cold.presents;
        }
    }
}

/* Takes out what is due, but for unit not. The queues are done. false: there
   is more, for later. */
static bool cold_round(uint64_t age, uint64_t presents, const NvnCold *not)
{
    const u64 now = armGetSystemTick();
    cold_marks(now);
    COLD_ADD(rounds, 1);
    for (uint32_t i = 0; i < g_cold.n; i++) {
        NvnCold *u = g_cold.unit[i];
        if (u == not || !cold_due(u, now, age, presents)) {
            continue;
        }
        const u64 t = armGetSystemTick();
        if (armTicksToNs(t - now) >= COLD_ROUND_NS) {
            return false;
        }
        cold_cool(u);
        cold_rest(&g_nvn.pools[u->slot - 1]);
        const uint64_t ns = armTicksToNs(armGetSystemTick() - t);
        COLD_MAX(unmap_max, ns);
    }
    return true;
}

/* At each present: units nothing has used for a while go, when memory is
   short. */
static void cold_tick(void)
{
    if (!g_cold.n) {
        return;
    }
    g_cold.presents++;
    g_cold.epoch++;
    if (g_cold.presents < g_cold.next || !g_cold.hot) {
        return;
    }
    g_cold.next = g_cold.presents + COLD_LOOK;
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    if (used + COLD_FREE < total) {
        return;
    }
    const u64 now = armGetSystemTick();
    const bool tight =
        used + COLD_TIGHT > total ||
        (g_cold.failed_at && armTicksToNs(now - g_cold.failed_at) < COLD_FAILED_NS);
    const uint64_t age = tight ? COLD_TIGHT_NS : COLD_IDLE_NS;
    const uint64_t presents = tight ? COLD_TIGHT_PRESENTS : COLD_IDLE_PRESENTS;
    cold_marks(now);
    uint64_t due = 0, oldest = 0;
    for (uint32_t i = 0; i < g_cold.n; i++) {
        const NvnCold *u = g_cold.unit[i];
        if (cold_due(u, now, age, presents)) {
            const uint64_t late = armTicksToNs(now - u->used_at) - age;
            due += o2n_cold_bytes(&u->r, true) + (u->tail_map ? O2N_COLD_PAGE : 0);
            oldest = late > oldest ? late : oldest;
        }
    }
    if (!due || (due < (used + COLD_LOW < total ? COLD_BATCH : COLD_BATCH_LOW) &&
                 oldest < COLD_LATE_NS && !tight)) {
        return;
    }
    if (!cold_queues_done()) {
        /* Each such wait holds the picture up: less and less often. */
        COLD_ADD(gave_up, 1);
        g_cold.in_vain += g_cold.in_vain < 6;
        g_cold.next = g_cold.presents + ((uint64_t)COLD_LOOK << g_cold.in_vain);
        return;
    }
    g_cold.in_vain = 0;
    if (!cold_round(age, presents, NULL)) {
        g_cold.next = g_cold.presents + 5; /* the rest soon */
    }
}

/* The self-test: the pool's mappings go now. */
static uint32_t cold_cool_now(uint32_t slot)
{
    NvnCold *u = slot && slot <= NVN_MAX_POOLS ? g_nvn.pools[slot - 1].cold : NULL;
    if (!u || !u->hot || !cold_queues_done()) {
        return k_fail;
    }
    cold_cool(u);
    cold_rest(&g_nvn.pools[slot - 1]);
    return 0;
}

/* The device is about to be closed (after the self-test: no pool is left). */
static void cold_device_reset(void)
{
    while (g_cold.n) {
        cold_destroy(&g_nvn.pools[g_cold.unit[g_cold.n - 1]->slot - 1]);
    }
    g_cold.done = 0; /* the next queues count from 0 */
}

/* Any thread: relaxed reads. */
void o2n_nvn_cold_log_status(bool final)
{
    static uint64_t told;
    const uint32_t n = __atomic_load_n(&g_cold.n, __ATOMIC_RELAXED), w = g_cold.warmed;
    const uint64_t sum = (uint64_t)w + g_cold.cooled + g_cold.failed + n + (g_cold.no_bytes >> 24);
    if (!sum || (sum == told && !final)) {
        return;
    }
    told = sum;
    O2N_INFO_LONG("NVN: cold pools: %u with %lu MiB of textures, %u of them mapped for the GPU now "
                  "(%lu MiB); mapped %u times for a use (%lu us on average, %lu us at most), taken "
                  "out %u times in %u rounds (the queues took %lu us at most, a pool %lu us), %u "
                  "rounds given up; %u times no memory; pools that stay mapped by their first texture: "
                  "%u for its smaller levels, %u its flags, %u its layout, %u no file's, %u for "
                  "want of room (%lu MiB)%s",
                  n, (unsigned long)(g_cold.bytes >> 20), g_cold.hot,
                  (unsigned long)(g_cold.hot_bytes >> 20), w,
                  (unsigned long)(w ? g_cold.warm_ns / w / 1000 : 0),
                  (unsigned long)(g_cold.warm_max / 1000), g_cold.cooled, g_cold.rounds,
                  (unsigned long)(g_cold.idle_max / 1000),
                  (unsigned long)(g_cold.unmap_max / 1000), g_cold.gave_up, g_cold.failed,
                  g_cold.no[COLD_NO_LEVELS], g_cold.no[COLD_NO_FLAGS], g_cold.no[COLD_NO_LAYOUT],
                  g_cold.no[COLD_NO_FILE], g_cold.no[COLD_NO_ROOM],
                  (unsigned long)(g_cold.no_bytes >> 20), final ? "; final" : "");
}
