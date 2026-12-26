/* --- o2n-local: copies on the SD card (o2n/cardstore.h) ----------------------
 *
 * With zram_card_mib set, the compressed copies of idle pools, and those of
 * the lazy heap's chunks the game has never asked back and has left alone for
 * a while, go on to a file next to the game's shaders. Included by zram.c:
 * the words are its own. */
#define CARD_NAME "memory.swap"
#define CARD_STACK 0x4000
#define CARD_PRIO 0x1b /* above every game thread: a pinned one may spin for a copy */
#define CARD_CORES 0x7
/* Copies go while less than this is free, a block when this much may go, and
   no more than this in one run (the card's wear). */
#define CARD_BELOW (512ull << 20)
#define CARD_LEAST (128u << 10)
#define CARD_WRITTEN_MAX (3ull << 30)
/* A heap chunk's copy stays in RAM this long at least, twice this at most. */
#define CARD_AGE_NS (15ull * 1000000000ull)
/* A heap chunk the game once asked back goes too when it has stayed packed for
   this many looks (CARD_AGE_NS apart) since: in a long session nearly every
   chunk came back once, and their copies filled up to 200 MiB of RAM. */
static uint32_t g_card_was_looks = 5;
#define CARD_IDLE_NS (250ll * 1000000ll)
#define CARD_REST_MAX_NS (40ll * 1000000ll)

static struct {
    Thread t;
    FsFile f;
    uint32_t bell;
    uint32_t test;             /* the self-test runs: move at once, whatever the memory */
    bool up;
    uint64_t *prev, *ripe;     /* per heap chunk: packed at the last look; at the last two */
    uint64_t *old;             /* came back once, but packed for g_card_was_looks looks */
    uint32_t was_ripe;         /* copies in RAM at the last look that go by old alone */
    u64 look;
    uint32_t full_blocks;      /* blocks in use at the last look */
    uint64_t at[2];            /* where each source goes on */
    uint64_t kinds[2];         /* copies moved, per source */
    uint64_t write_ns, write_max, read_ns, read_max, wait_ns, wait_max; /* log figures */
} g_cs;

static void card_note(uint64_t *sum, uint64_t *most, u64 t0)
{
    uint64_t ns = armTicksToNs(armGetSystemTick() - t0);
    __atomic_add_fetch(sum, ns, __ATOMIC_RELAXED);
    if (ns > __atomic_load_n(most, __ATOMIC_RELAXED)) {
        __atomic_store_n(most, ns, __ATOMIC_RELAXED);
    }
}

static int card_read(uint64_t off, void *dst, size_t n)
{
    u64 got = 0, t0 = armGetSystemTick();
    Result rc = fsFileRead(&g_cs.f, (s64)off, dst, n, FsReadOption_None, &got);
    card_note(&g_cs.read_ns, &g_cs.read_max, t0);
    return R_FAILED(rc) || got != n;
}

static int card_write(uint64_t off, const void *src, size_t n)
{
    u64 t0 = armGetSystemTick();
    Result rc = fsFileWrite(&g_cs.f, (s64)off, src, n, FsWriteOption_None);
    card_note(&g_cs.write_ns, &g_cs.write_max, t0);
    return R_FAILED(rc);
}

/* Any thread, the exception entry too: no libnx lock. */
static void card_ring(void)
{
    __atomic_add_fetch(&g_cs.bell, 1, __ATOMIC_SEQ_CST);
    svcSignalToAddress(&g_cs.bell, SignalType_Signal, 0, 1);
}

static const O2nCardOps k_card_ops = {card_read, card_write, own_wait, card_ring};

static bool card_load(uint32_t word, uint8_t *dst)
{
    u64 t0 = armGetSystemTick();
    bool ok = o2n_card_load(&g_card, word, dst);
    card_note(&g_cs.wait_ns, &g_cs.wait_max, t0);
    return ok;
}

/* Idle pools: every copy in RAM. */
#define CARD_TIGHT (200ull << 20)
static bool g_card_tight; /* less than CARD_TIGHT is free (card_wanted) */
static uint64_t card_own_next(uint64_t idx, uint32_t **ref, uint32_t *word)
{
    const uint64_t n = g_own.g->size >> O2N_GB_SHIFT;
    for (; idx < n; idx++) {
        uint32_t *w = own_ref(idx);
        if (!w) {
            idx |= O2N_OWN_LEAF - 1; /* nothing packed in this leaf's 64 MiB */
            continue;
        }
        uint32_t r = __atomic_load_n(w, __ATOMIC_ACQUIRE);
        /* What finalized pools left stays in RAM while there is some: the game
           may write there, or make its pools over it again, and then it
           should not wait for the card. */
        if (r && r < O2N_CARD_WORD && !g_card_tight && o2n_own_is_loose(&g_own, idx)) {
            continue;
        }
        if (r && r < O2N_CARD_WORD) {
            *ref = w;
            *word = r;
            return idx;
        }
    }
    return n;
}

static void card_own_drop(uint32_t word)
{
    own_free(word);
}

/* A heap chunk's copy as the card takes them: its size, then the data in one
   piece. Card thread; good until the next call. */
static const uint8_t *card_heap_at(uint32_t word)
{
    static uint8_t z[O2N_GB_CHUNK / 4 * 3 + 2];
    const Copy k = copy_of(word);
    const uint8_t *d = copy_data(&k, z + 2);
    z[0] = (uint8_t)k.n;
    z[1] = (uint8_t)(k.n >> 8);
    if (d != z + 2) {
        memcpy(z + 2, d, k.n);
    }
    return z;
}

/* The lazy heap: copies that stayed (card_look) of chunks never asked back, or
   not for a long while. */
static uint64_t card_heap_next(uint64_t idx, uint32_t **ref, uint32_t *word)
{
    O2nCommit *c = &g_o2n_commit;
    const uint64_t n = c->cap >> c->shift;
    while (idx < n) {
        const uint64_t was = __atomic_load_n(&g_z.was[idx / 64], __ATOMIC_RELAXED);
        uint64_t bits = (g_cs.ripe[idx / 64] & (~was | g_cs.old[idx / 64])) >> (idx % 64);
        if (!bits) {
            idx = (idx | 63) + 1;
            continue;
        }
        idx += (uint64_t)__builtin_ctzll(bits);
        if (idx >= n) {
            break;
        }
        uint32_t r = __atomic_load_n(&c->zrec[idx], __ATOMIC_ACQUIRE);
        if (r && r < O2N_CARD_WORD) {
            *ref = &c->zrec[idx];
            *word = r;
            return idx;
        }
        idx++;
    }
    return n;
}

static void card_look(void)
{
    O2nCommit *c = &g_o2n_commit;
    const uint64_t n = c->cap >> c->shift;
    u64 now = armGetSystemTick();
    if (g_cs.look && armTicksToNs(now - g_cs.look) < CARD_AGE_NS) {
        return;
    }
    g_cs.look = now;
    uint32_t in_use = 0;
    g_cs.was_ripe = 0;
    for (uint32_t b = 0; b < g_card.blocks; b++) {
        in_use += __atomic_load_n(&g_card.live[b], __ATOMIC_RELAXED) != 0;
    }
    __atomic_store_n(&g_cs.full_blocks, in_use, __ATOMIC_RELAXED);
    for (uint64_t i = 0; i < n; i += 64) {
        uint64_t in = 0, old = 0;
        for (uint64_t k = 0; k < 64 && i + k < n; k++) {
            uint32_t r = __atomic_load_n(&c->zrec[i + k], __ATOMIC_RELAXED);
            const bool here = r && r < O2N_CARD_WORD;
            in |= (uint64_t)here << k;
            /* zram_was clears the count when the chunk comes back. */
            uint8_t a = __atomic_load_n(&g_z.stay[i + k], __ATOMIC_RELAXED);
            a = !here ? 0 : a < 255 ? (uint8_t)(a + 1) : a;
            __atomic_store_n(&g_z.stay[i + k], a, __ATOMIC_RELAXED);
            old |= (uint64_t)(a >= g_card_was_looks) << k;
        }
        g_cs.old[i / 64] = old;
        g_cs.was_ripe += (uint32_t)__builtin_popcountll(
            old & in & __atomic_load_n(&g_z.was[i / 64], __ATOMIC_RELAXED));
        g_cs.ripe[i / 64] = g_cs.prev[i / 64] & in;
        g_cs.prev[i / 64] = in;
    }
}

static bool card_wanted(void)
{
    if (__atomic_load_n(&g_cs.test, __ATOMIC_ACQUIRE)) {
        return !g_card.broken;
    }
    u64 used = 0, total = 0;
    svcGetInfo(&used, InfoType_UsedMemorySize, CUR_PROCESS_HANDLE, 0);
    svcGetInfo(&total, InfoType_TotalMemorySize, CUR_PROCESS_HANDLE, 0);
    g_card_tight = used >= total || total - used < CARD_TIGHT;
    return !g_card.broken && g_card.written * O2N_CARD_BLOCK < CARD_WRITTEN_MAX &&
           used < total && total - used < CARD_BELOW;
}

/* Whether copies that hardly get smaller may be made: they go to the card. A
   quarter of the file stays for the others. */
static bool card_takes_big(void)
{
    return g_cs.up && !g_card.broken && g_card.written * O2N_CARD_BLOCK < CARD_WRITTEN_MAX / 2 &&
           __atomic_load_n(&g_card.now, __ATOMIC_RELAXED) &&
           g_cs.full_blocks < g_card.blocks / 4 * 3;
}

/* Card thread: one block from the first source that has enough. */
static bool card_move(void)
{
    const O2nCardSource src[2] = {
        {g_own.g->size >> O2N_GB_SHIFT, card_own_next, own_at, card_own_drop},
        {g_o2n_commit.cap >> g_o2n_commit.shift, card_heap_next, card_heap_at, store_free},
    };
    const bool test = __atomic_load_n(&g_cs.test, __ATOMIC_ACQUIRE);
    card_look();
    for (uint32_t k = 0; k < (test ? 1u : 2u); k++) {
        const bool whole = !g_cs.at[k];
        uint32_t freed = 0;
        O2nCardResult r = o2n_card_move(&g_card, &src[k], &g_cs.at[k], test ? 1 : CARD_LEAST,
                                        &freed);
        g_cs.kinds[k] += freed;
        if (freed) {
            o2n_commit_oom_freed(&g_o2n_commit); /* a thread may wait for this memory */
        }
        if (r == O2N_CARD_MOVED) {
            return true;
        }
        if (r != O2N_CARD_LITTLE) {
            return false;
        }
        g_cs.at[k] = 0; /* the rest of a lap: once more from the start, unless it was all */
        if (!whole) {
            return true;
        }
    }
    return false;
}

static void card_main(void *arg)
{
    (void)arg;
    for (;;) {
        const uint32_t bell = __atomic_load_n(&g_cs.bell, __ATOMIC_ACQUIRE);
        if (o2n_card_serve(&g_card)) {
            continue;
        }
        int64_t rest = CARD_IDLE_NS;
        if (card_wanted()) {
            const uint64_t w0 = g_cs.write_ns;
            if (card_move()) {
                /* As long as the write took, for the game's own reads; at once
                   while a thread waits for memory. */
                rest = (int64_t)(g_cs.write_ns - w0);
                rest = rest < CARD_REST_MAX_NS ? rest : CARD_REST_MAX_NS;
                if (__atomic_load_n(&g_o2n_commit.oom_want, __ATOMIC_RELAXED)) {
                    rest = 0;
                }
            }
        }
        if (rest > 0) {
            svcWaitForAddress(&g_cs.bell, ArbitrationType_WaitIfEqual, bell, rest);
        }
    }
}

/* At boot, on own_test's two chunks: packed, moved to the card, then touched
   (the exception entry fetches them); the same again, brought back as for the
   GPU; the same again, forgotten. Everything is undone. */
static bool card_test(void)
{
    O2nGiveback *g = &g_o2n_gb;
    const uint64_t side = g_o2n_gate.lazy_side, size = O2N_GB_CHUNK, words = 2 * size / 8;
    const uint64_t a = side + O2N_SIDE_SIZE - (4ull << 20) - 4 * size;
    if (o2n_commit_svc_map(a, 2 * size)) {
        return false;
    }
    const uint64_t given = g->given, peak = g->peak, taken = g->taken, faults = g->faults;
    o2n_summary_write("Stopped in the card store's self-test at boot (a copy on the SD card did "
                      "not come back). See last.log.");
    O2N_INFO("card store: self-test on 0x%lx (if the log ends here, a copy on the SD card does "
             "not come back)",
             (unsigned long)a);
    o2n_logfile_pump();
    volatile uint64_t *w = (volatile uint64_t *)(uintptr_t)a;
    const uint64_t idx = (a - g->base) >> O2N_GB_SHIFT;
    for (uint64_t i = 0; i < words; i++) {
        w[i] = own_pattern(i);
    }
    uint64_t bad[3] = {0, 0, 0}, there[3] = {0, 0, 0};
    uint32_t rc = 0;
    bool again = false, full = false;
    const O2nGbOps ops = {o2n_commit_svc_unmap, o2n_commit_svc_map, o2n_safe_all_zero};
    for (uint32_t k = 0; k < 3; k++) {
        for (uint64_t c = a; c < a + 2 * size; c += size) {
            (void)o2n_zown_pack(c, o2n_zown_read(c), NULL, &again, &full);
        }
        __atomic_store_n(&g_cs.test, 1, __ATOMIC_RELEASE);
        card_ring();
        for (uint32_t t = 0; t < 5000 && there[k] < 2; t++) {
            svcSleepThread(1000000);
            there[k] = (uint64_t)o2n_card_word(o2n_own_word(&g_own, idx)) +
                       o2n_card_word(o2n_own_word(&g_own, idx + 1));
        }
        __atomic_store_n(&g_cs.test, 0, __ATOMIC_RELEASE);
        if (there[k] < 2 || k == 2) {
            break;
        }
        if (k == 1) {
            rc = o2n_gb_back(g, a, 2 * size, &ops);
        }
        for (uint64_t i = 0; i < words; i++) {
            bad[k] += w[i] != own_pattern(i);
        }
    }
    const uint64_t now = g_card.now;
    (void)o2n_commit_svc_unmap(a, 2 * size);
    (void)o2n_gb_forget(g, a, 2 * size);
    g->given = given;
    g->peak = peak;
    g->taken = taken;
    g->faults = faults;
    const bool ok = there[0] == 2 && there[1] == 2 && there[2] == 2 && !bad[0] && !bad[1] && !rc &&
                    now == 2 && !g_card.now && !g_own.now && !g_own_pages && !g_card.bad &&
                    !g_card.broken && !g_own.bad;
    O2N_INFO("card store: self-test: %lu, %lu and %lu of 2 chunks went to the card; touched: %lu "
             "words wrong; for the GPU: %lu words wrong (0x%x); forgotten with %lu copies left; a "
             "block written in %lu us at most, read in %lu us at most, a chunk back in %lu us at "
             "most -> %s",
             (unsigned long)there[0], (unsigned long)there[1], (unsigned long)there[2],
             (unsigned long)bad[0], (unsigned long)bad[1], rc, (unsigned long)g_card.now,
             (unsigned long)(g_cs.write_max / 1000), (unsigned long)(g_cs.read_max / 1000),
             (unsigned long)(g_cs.wait_max / 1000), ok ? "ok" : "FAILED");
    g_own.made = g_own.touched = g_own.back = g_own.dropped = g_own.zero = g_own.refused = 0;
    g_own_back_ns = g_own_back_max = 0;
    g_card.moved = g_card.bytes = g_card.raced = g_card.written = g_card.reads = 0;
    g_card.loads = g_card.retries = 0;
    g_cs.write_ns = g_cs.write_max = g_cs.read_ns = g_cs.read_max = 0;
    g_cs.wait_ns = g_cs.wait_max = 0;
    g_cs.kinds[0] = g_cs.kinds[1] = 0;
    return ok;
}

/* The file, of mib MiB, made if it is missing or too small: its blocks. */
static uint32_t card_file(const char *dir, uint32_t mib)
{
    const char *dev = "sdmc:";
    char path[FS_MAX_PATH];
    FsFileSystem *sd = fsdevGetDeviceFileSystem("sdmc");
    const s64 want = (s64)mib << 20;
    if (!sd || strncmp(dir, dev, strlen(dev)) != 0 ||
        snprintf(path, sizeof(path), "%s/%s", dir + strlen(dev), CARD_NAME) >= (int)sizeof(path)) {
        O2N_ERR("card store: no place for its file in %s", dir);
        return 0;
    }
    const u32 mode = FsOpenMode_Read | FsOpenMode_Write;
    const u64 t0 = armGetSystemTick();
    bool made = false;
    Result rc = fsFsOpenFile(sd, path, mode, &g_cs.f);
    if (R_FAILED(rc)) {
        rc = fsFsCreateFile(sd, path, want, 0);
        made = R_SUCCEEDED(rc);
        rc = made ? fsFsOpenFile(sd, path, mode, &g_cs.f) : rc;
    }
    if (R_FAILED(rc)) {
        O2N_ERR("card store: %s, %u MiB: 0x%x (is the SD card full?); copies stay in RAM", path,
                mib, rc);
        return 0;
    }
    s64 size = 0;
    rc = fsFileGetSize(&g_cs.f, &size);
    if (R_SUCCEEDED(rc) && size < want) {
        made = R_SUCCEEDED(fsFileSetSize(&g_cs.f, want));
        rc = fsFileGetSize(&g_cs.f, &size);
    }
    if (R_FAILED(rc) || size < (s64)O2N_CARD_BLOCK * 16) {
        O2N_ERR("card store: %s holds %ld bytes (0x%x); copies stay in RAM", path, (long)size, rc);
        fsFileClose(&g_cs.f);
        return 0;
    }
    size = size < want ? size : want;
    O2N_INFO("card store: %s, %lu MiB%s in %lu ms", path, (unsigned long)(size >> 20),
             made ? ", made" : "", (unsigned long)(armTicksToNs(armGetSystemTick() - t0) / 1000000));
    uint64_t blocks = (uint64_t)size / O2N_CARD_BLOCK;
    return blocks < O2N_CARD_BLOCKS_MAX ? (uint32_t)blocks : O2N_CARD_BLOCKS_MAX;
}

bool o2n_zcard_start(const char *dir, uint32_t mib)
{
    if (!mib) {
        return false;
    }
    if (!o2n_zown_on() || g_o2n_commit.shift != 16) {
        O2N_INFO("card store: off (needs zram_idle_pools and 64 KiB chunks)");
        return false;
    }
    const uint32_t blocks = card_file(dir, mib);
    if (!blocks) {
        return false;
    }
    const size_t words = o2n_commit_bitmap_words(g_o2n_commit.cap, g_o2n_commit.shift);
    g_card.ops = &k_card_ops;
    g_card.blocks = blocks;
    g_card.live = calloc(blocks, sizeof(uint32_t));
    g_card.seq = calloc(blocks, sizeof(uint32_t));
    g_cs.prev = calloc(words, sizeof(uint64_t));
    g_cs.ripe = calloc(words, sizeof(uint64_t));
    g_cs.old = calloc(words, sizeof(uint64_t));
    __atomic_store_n(&g_z.stay, calloc(words * 64, sizeof(uint8_t)), __ATOMIC_RELEASE);
    g_card.batch = memalign(PAGE, O2N_CARD_BLOCK);
    bool ok = g_card.live && g_card.seq && g_cs.prev && g_cs.ripe && g_cs.old && g_z.stay &&
              g_card.batch;
    for (uint32_t i = 0; i < O2N_CARD_CACHE; i++) {
        g_card.cache[i] = memalign(PAGE, O2N_CARD_BLOCK);
        ok = ok && g_card.cache[i];
    }
    /* What the last run left in the file is told by its number: this run's
       start elsewhere. */
    const uint32_t from = (uint32_t)(armGetSystemTick() >> 4) | 1u;
    for (uint32_t i = 0; ok && i < blocks; i++) {
        g_card.seq[i] = from;
    }
    Result rc = ok ? threadCreate(&g_cs.t, card_main, NULL, NULL, CARD_STACK, CARD_PRIO, -2)
                   : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    if (R_SUCCEEDED(rc)) {
        svcSetThreadCoreMask(g_cs.t.handle, -3, CARD_CORES);
        rc = threadStart(&g_cs.t);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("card store: its thread or its memory: 0x%x; copies stay in RAM", rc);
        fsFileClose(&g_cs.f);
        return false; /* what was allocated stays: a few MiB, once */
    }
    o2n_gate_note_own_thread("card store", g_cs.t.handle);
    if (!card_test()) {
        g_card.broken = true; /* the thread stays, for copies that are there */
        O2N_ERR("card store: the self-test failed; copies stay in RAM");
        return false;
    }
    g_cs.up = true;
    O2N_INFO("card store: compressed copies of idle pools, and of heap chunks left alone for %u s, "
             "go to the SD card while less than %lu MiB are free (zram_card_mib = %u)",
             (unsigned)(CARD_AGE_NS / 1000000000ull), (unsigned long)(CARD_BELOW >> 20), mib);
    return true;
}

static void card_log_status(bool final)
{
    const O2nCard *c = &g_card;
    static uint64_t told;
    const uint64_t sum = c->moved + c->loads + c->raced + c->bad + c->nofree;
    if (!g_cs.up || (sum == told && !final)) {
        return;
    }
    O2N_INFO("card store: %lu copies made of chunks that hardly get smaller; %u copies in RAM may "
             "go although the chunk came back once",
             (unsigned long)g_own_big, g_cs.was_ripe);
    told = sum;
    uint32_t used = 0;
    for (uint32_t i = 0; i < c->blocks; i++) {
        used += __atomic_load_n(&c->live[i], __ATOMIC_RELAXED) != 0;
    }
    const uint64_t w = c->written, r = c->reads + c->written, l = c->loads;
    O2N_INFO_LONG("card store: %lu copies on the SD card now, in %u of %u blocks; %lu went there "
                  "in all (%lu of idle pools, %lu of the heap; %lu MiB), %lu changed meanwhile, "
                  "%lu times no free block; %lu blocks written, %lu us each, the longest %lu ms; "
                  "%lu read back for %lu copies asked for, %lu us a read, the longest %lu ms; a "
                  "copy was there after %lu us on average, %lu ms at most; %lu reads tried again, "
                  "%lu copies lost%s%s",
                  (unsigned long)c->now, used, c->blocks, (unsigned long)c->moved,
                  (unsigned long)g_cs.kinds[0], (unsigned long)g_cs.kinds[1],
                  (unsigned long)(c->bytes >> 20), (unsigned long)c->raced,
                  (unsigned long)c->nofree, (unsigned long)w,
                  (unsigned long)(w ? g_cs.write_ns / w / 1000 : 0),
                  (unsigned long)(g_cs.write_max / 1000000), (unsigned long)c->reads,
                  (unsigned long)l, (unsigned long)(r ? g_cs.read_ns / r / 1000 : 0),
                  (unsigned long)(g_cs.read_max / 1000000),
                  (unsigned long)(l ? g_cs.wait_ns / l / 1000 : 0),
                  (unsigned long)(g_cs.wait_max / 1000000), (unsigned long)c->retries,
                  (unsigned long)c->bad,
                  c->broken ? "; A WRITE FAILED: nothing goes there any more" : "",
                  final ? "; final" : "");
}
