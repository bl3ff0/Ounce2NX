/*
 * o2n-local: late textures. Part of nvn_dk.c (included after nvn_cold.inc).
 *
 * A game that loads each texture into a small GPU-only pool of its own makes
 * hundreds of them within a few frames when a scene changes. Each needs a GPU
 * memory block, which takes the system's GPU driver over a millisecond, and the
 * game waits for every one: the picture stands still for a second or two.
 *
 * Such a texture gets its image at once, but pointed at a sparse range that
 * reads zero, and no block. The block is made when the replay reaches the first
 * command that binds or copies the texture (late_warm), or before that while
 * the service thread has nothing to do (o2n_nvn_late_idle), a few milliseconds
 * a frame. The descriptor the game registered then gets the real address when
 * its id is first bound (late_bind): g_nvn_late_ids has the ids to look at, and
 * they are in g_nvn_cold_ids too, so that every other bind costs one test.
 *
 * Service thread only, but for what says so.
 */
#define LATE_SPAN (16ull << 20)       /* the sparse range: the largest image it stands in for */
#define LATE_Q 8192u                  /* textures waiting for an idle moment */
#define LATE_FREE (112ull << 20)      /* less free memory than this: only on use */

uint64_t g_nvn_late_ids[NVN_REG_IDS / 64]; /* game threads set bits (nvn.c register_tex) */
uint64_t g_nvn_late_at, g_nvn_late_span = LATE_SPAN;
/* [0]: on; [1]: idle milliseconds a frame. Read at every use: may be changed
   while the game runs. */
uint32_t g_o2n_late_set[2] = {1, 6};
/* [0] made late, [1] blocks made at a use, [2] when idle, [3] microseconds of
   [1], [4] of [2], [5] descriptors given their address, [6] failed, [7] the
   longest one in microseconds. */
uint64_t g_o2n_late_stat[8];

static struct {
    bool tried;
    uint32_t head, tail;
    uint64_t idle_ns; /* spent idle since the last present */
    struct {
        uint32_t slot, gen;
    } q[LATE_Q];
} g_late;

void o2n_nvn_set_late(bool on)
{
    g_o2n_late_set[0] = on;
}

static bool late_on(void)
{
    /* After the self-test, which wants blocks (its cold pools' part passed). */
    return __atomic_load_n(&g_o2n_late_set[0], __ATOMIC_RELAXED) &&
           __atomic_load_n(&g_nvn_cold_test, __ATOMIC_ACQUIRE) == 1 && o2n_nvn_cold_wanted() &&
           o2n_nvn_own_images() && o2n_nvn_tex_pools() <= 1; /* the id table has one pool's */
}

/* Whether texture t (image layout il, isize bytes at ioff of pool ph) waits:
   data the game loaded into a pool only the GPU uses (as cold_takes), with no
   block yet. */
static bool late_takes(const NvnPoolHost *ph, const NvnTex *t, const DkImageLayout *il,
                       uint64_t ioff, uint64_t isize)
{
    const uint64_t a = (uint64_t)(uintptr_t)ph->cpu, off = a - g_o2n_gb.base;
    if (!late_on() || ph->cold || ph->flags != (NVN_POOL_CPU_NO_ACCESS | NVN_POOL_GPU_CACHED) ||
        !a || ((a | ph->size) & 0xFFF) || off >= g_o2n_gb.size ||
        ph->size > g_o2n_gb.size - off || o2n_commit_inside(&g_o2n_commit, a) ||
        !idle_unused(ph) || !isize || isize > LATE_SPAN || (ioff & 0x1FF)) {
        return false;
    }
    uint32_t bw = 1, bh = 1;
    o2n_nvn_block_size(t->format, &bw, &bh);
    return t->target != NVN_TARGET_BUFFER && t->samples <= 1 && o2n_nvn_cold_layout(il) &&
           !(t->flags & (NVN_TEX_DISPLAY | NVN_TEX_VIDEO_DECODE | NVN_TEX_COMPRESSIBLE |
                         NVN_TEX_LINEAR | NVN_TEX_SPARSE | NVN_TEX_LINEAR_RENDER_TARGET)) &&
           (t->has_layout || bw != 1 || bh != 1);
}

static bool late_tex(uint32_t slot, NvnTexHost *h, NvnPoolHost *ph, const DkImageLayout *il,
                     uint64_t ioff, bool exact)
{
    if (!g_nvn_late_at) {
        if (g_late.tried) {
            return false;
        }
        g_late.tried = true;
        g_nvn_late_at = o2n_nvn_cold_range(LATE_SPAN);
        if (!g_nvn_late_at) {
            return false;
        }
        O2N_INFO("NVN: late textures: small textures get their GPU memory block at their first "
                 "use, or up to %u ms a frame while nothing else is to do (gpu_late_textures)",
                 g_o2n_late_set[1]);
    }
    if (!o2n_nvn_cold_image(&h->img, il, g_nvn_late_at)) {
        return false;
    }
    h->late_off = ioff;
    h->late_serial = __atomic_load_n(&ph->serial, __ATOMIC_ACQUIRE);
    h->late_exact = exact;
    h->was_late = 1;
    h->late = 1;
    /* Its block will be the pool's: no textures mapped on use there (cold_fits;
       the driver maps no memory that a block has partly taken). */
    ph->late_in = h->late_serial + 1;
    if (g_late.head - g_late.tail < LATE_Q) {
        g_late.q[g_late.head % LATE_Q].slot = slot;
        g_late.q[g_late.head % LATE_Q].gen = h->gen;
        g_late.head++;
    }
    __atomic_add_fetch(&g_o2n_late_stat[0], 1, __ATOMIC_RELAXED);
    return true;
}

/* The texture gets its block, as tex_init would have made it. */
static bool late_warm(NvnTexHost *h, bool idle)
{
    if (!h->pool || h->pool > NVN_MAX_POOLS) {
        return false;
    }
    NvnPoolHost *ph = &g_nvn.pools[h->pool - 1];
    if (!ph->used || __atomic_load_n(&ph->serial, __ATOMIC_ACQUIRE) != h->late_serial) {
        __atomic_store_n(&h->late, 0, __ATOMIC_RELEASE); /* its memory is gone: zeros for good */
        return true;
    }
    const u64 t0 = armGetSystemTick();
    bool ok = false;
    g_range_exact = h->late_exact;
    NvnRange *e = range_get(h->pool, h->late_off, h->ibytes);
    g_range_exact = 0;
    if (e && !e->image) {
        const uint64_t moff = h->late_off - e->lo;
        uint8_t *cpu = ph->cpu + e->lo;
        if (!e->ximg) {
            /* No line of the CPU's may be written back later (its memory may
               have been kept compressed until now). */
            armDCacheFlush(cpu, e->hi - e->lo);
            e->ximg = o2n_nvn_ximg_create(h->pool, e->mb, cpu, e->hi - e->lo, ph->flags);
        }
        const uint64_t gpu = e->ximg ? o2n_nvn_ximg_generic(h->pool, e->ximg) : 0;
        if (gpu && o2n_nvn_late_place(&h->img, gpu + moff)) {
            h->gpu = e->gpu + moff;
            __atomic_store_n(&h->late, 0, __ATOMIC_RELEASE);
            ok = true;
        }
    }
    const uint64_t us = armTicksToNs(armGetSystemTick() - t0) / 1000;
    if (!ok) {
        const uint64_t n = __atomic_add_fetch(&g_o2n_late_stat[6], 1, __ATOMIC_RELAXED);
        if (n <= 8 || !(n & (n - 1))) {
            O2N_ERR("NVN: a late texture (%ux%u format 0x%x, memory pool %u) got no memory block: "
                    "it reads zero until it does (%lu times so far)",
                    h->width, h->height, h->format, h->pool, (unsigned long)n);
        }
        return false;
    }
    __atomic_add_fetch(&g_o2n_late_stat[idle ? 2 : 1], 1, __ATOMIC_RELAXED);
    __atomic_add_fetch(&g_o2n_late_stat[idle ? 4 : 3], us, __ATOMIC_RELAXED);
    if (us > g_o2n_late_stat[7]) {
        __atomic_store_n(&g_o2n_late_stat[7], us, __ATOMIC_RELAXED);
    }
    return true;
}

/* The replay binds a texture id that was registered while its texture was
   late: its descriptor may still hold the sparse range's address. false: no
   memory for it now (at the next present again). */
static bool late_bind(uint32_t id, bool image)
{
    const uint64_t bit = 1ull << (id % 64);
    if (!(__atomic_load_n(&g_nvn_late_ids[id / 64], __ATOMIC_ACQUIRE) & bit)) {
        return true;
    }
    /* Taken first: a registration from now on sets it again. */
    __atomic_fetch_and(&g_nvn_late_ids[id / 64], ~bit, __ATOMIC_ACQ_REL);
    const NvnRegEntry *e = image ? nvn_reg_find_image(id) : nvn_reg_find(false, id);
    NvnTexHost *h = e ? nvn_tex_host(__atomic_load_n(&e->slot, __ATOMIC_ACQUIRE)) : NULL;
    if (!h || !h->used || !h->ok) {
        return true;
    }
    if (h->late && !late_warm(h, false)) {
        __atomic_fetch_or(&g_nvn_late_ids[id / 64], bit, __ATOMIC_RELEASE); /* tried again */
        return false;
    }
    if (h->was_late && o2n_nvn_late_desc(id, image)) {
        __atomic_add_fetch(&g_o2n_late_stat[5], 1, __ATOMIC_RELAXED);
        if (g_cold.q) {
            dkCmdBufBarrier(g_cold.q->cb, DkBarrier_None,
                            DkInvalidateFlags_Image | DkInvalidateFlags_Descriptors |
                                DkInvalidateFlags_L2Cache);
        }
    }
    return true;
}

/* Nothing to do: one block for the texture that has waited longest. false:
   nothing done. */
bool o2n_nvn_late_idle(void)
{
    if (g_late.head == g_late.tail) {
        return false;
    }
    /* Twice that while many wait: a scene is being loaded. */
    if (g_late.idle_ns >= (uint64_t)__atomic_load_n(&g_o2n_late_set[1], __ATOMIC_RELAXED) *
                              (g_late.head - g_late.tail > 128 ? 2000000ull : 1000000ull)) {
        return false;
    }
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    if (used + LATE_FREE > total) {
        return false;
    }
    while (g_late.head != g_late.tail) {
        const uint32_t slot = g_late.q[g_late.tail % LATE_Q].slot;
        const uint32_t gen = g_late.q[g_late.tail % LATE_Q].gen;
        g_late.tail++;
        NvnTexHost *h = nvn_tex_host(slot);
        if (!h || !h->used || !h->ok || h->fini || h->gen != gen || !h->late) {
            continue;
        }
        NvnGuard g;
        const u64 t0 = armGetSystemTick();
        if (GUARD_TRY(&g)) {
            g_o2n_late_set[1] = 0;
            return false;
        }
        (void)late_warm(h, true);
        GUARD_END(&g);
        g_late.idle_ns += armTicksToNs(armGetSystemTick() - t0);
        return true;
    }
    return false;
}

/* At each present. */
static void late_tick(void)
{
    g_late.idle_ns = 0;
}

static void late_device_reset(void)
{
    if (g_nvn_late_at) {
        o2n_nvn_cold_range_free(g_nvn_late_at, LATE_SPAN);
    }
    g_nvn_late_at = 0;
    g_late.tried = false;
    g_late.head = g_late.tail = 0;
}

/* Any thread: relaxed reads. */
void o2n_nvn_late_log_status(void)
{
    static uint64_t told;
    const uint64_t *s = g_o2n_late_stat;
    const uint64_t sum = s[0] + s[1] + s[2] + s[5] + s[6];
    if (!sum || sum == told) {
        return;
    }
    told = sum;
    O2N_INFO_LONG("NVN: late textures: %lu made without a GPU memory block; %lu got one at a use "
                  "(%lu us on average), %lu while nothing else was to do (%lu us on average), the "
                  "longest %lu us; %lu descriptors given their address; %lu times no memory",
                  (unsigned long)s[0], (unsigned long)s[1], (unsigned long)(s[1] ? s[3] / s[1] : 0),
                  (unsigned long)s[2], (unsigned long)(s[2] ? s[4] / s[2] : 0),
                  (unsigned long)s[7], (unsigned long)s[5], (unsigned long)s[6]);
}
