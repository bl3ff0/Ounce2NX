/* o2n-local. Memory of the console's menus for the game: see o2n/lend.h. */
#include <string.h>
#include <switch.h>

#include "o2n/commit.h"
#include "o2n/lend.h"
#include "o2n/log.h"

/* Left to the menus: the controller window, an error window, the keyboard. */
#define LEND_LEAVE (128ull << 20)
#define LEND_WAIT_NS 2000000000ull
#define LEND_POOL 1u /* the menus' */
#define LEND_CODE 0x8000000ull
#define LEND_STUB_PAGE 0x1000u
#define LEND_NAME "o2nlend"

extern const uint8_t o2n_lend_stub[], o2n_lend_params[], o2n_lend_stub_end[];

uint64_t g_o2n_lent;

/* What was mapped (absolute addresses): written before the game starts. */
static struct {
    uint64_t lo, hi;
} g_lent[O2N_LEND_MAX];
static uint32_t g_lent_n;

bool o2n_lend_has(uint64_t addr, uint64_t size)
{
    for (uint32_t i = 0; i < g_lent_n; i++) {
        if (addr >= g_lent[i].lo && addr + size <= g_lent[i].hi) {
            return true;
        }
    }
    return false;
}

uint64_t o2n_lend_edge(uint64_t lo, uint64_t hi)
{
    for (uint32_t i = 0; i < g_lent_n; i++) {
        if (g_lent[i].lo > lo && g_lent[i].lo < hi) {
            return g_lent[i].lo;
        }
        if (g_lent[i].hi > lo && g_lent[i].hi < hi) {
            return g_lent[i].hi;
        }
    }
    return 0;
}

typedef struct {
    char name[12];
    u32 version;
    u64 program_id;
    u64 code_address;
    s32 code_pages;
    u32 flags;
    Handle reslimit;
    s32 system_resource_pages;
} LendProcess;

typedef struct {
    uint64_t heap;
    uint64_t n;
    uint64_t size[O2N_LEND_MAX];
} LendParams;

/* One syscall mask word: the SVCs of ids that lie in group (24 each). */
static u32 cap_svcs(const uint8_t *ids, uint32_t n, uint32_t group)
{
    u32 mask = 0;
    for (uint32_t i = 0; i < n; i++) {
        if (ids[i] / 24 == group) {
            mask |= 1u << (ids[i] % 24);
        }
    }
    return (group << 29) | (mask << 5) | 0xF;
}

/* The helper's own limits: the system's, which a process without any gets,
   have no room for its heap. */
static Handle make_limit(uint64_t heap)
{
    const struct {
        LimitableResource what;
        u64 most;
    } v[] = {
        {LimitableResource_Memory, heap + (1ull << 20)}, /* its code and stack */
        {LimitableResource_Threads, 2},
        {LimitableResource_Events, 1},
        {LimitableResource_TransferMemories, O2N_LEND_MAX + 1},
        {LimitableResource_Sessions, 2},
    };
    Handle h = INVALID_HANDLE;
    Result rc = svcCreateResourceLimit(&h);
    for (uint32_t i = 0; R_SUCCEEDED(rc) && i < sizeof(v) / sizeof(v[0]); i++) {
        rc = svcSetResourceLimitLimitValue(h, v[i].what, v[i].most);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: the helper's limits: 0x%x", rc);
        if (h != INVALID_HANDLE) {
            svcCloseHandle(h);
        }
        return INVALID_HANDLE;
    }
    return h;
}

static Handle make_process(const LendParams *p)
{
    static const uint8_t ids[] = {0x01, 0x07, 0x15, 0x16, 0x1F, 0x21};
    const u32 caps[] = {
        /* priorities 28..63, cores 0..3 */
        (3u << 24) | (0u << 16) | (28u << 10) | (63u << 4) | 0x7,
        cap_svcs(ids, sizeof(ids), 0),
        cap_svcs(ids, sizeof(ids), 1),
        (0x30u << 15) | 0x3FFF, /* kernel version 3.0 at least */
        (32u << 16) | 0x7FFF,   /* handles */
    };
    LendProcess lp = {LEND_NAME, 1, 0x42000000006F324EULL, LEND_CODE, 1,
                      /* 64-bit, 39-bit addresses, the menus' pool */
                      1u | (3u << 1) | (LEND_POOL << 7), make_limit(p->heap), 0};
    Handle proc = INVALID_HANDLE;
    if (lp.reslimit == INVALID_HANDLE) {
        return INVALID_HANDLE;
    }
    Result rc = svcCreateProcess(&proc, &lp, caps, sizeof(caps) / sizeof(caps[0]));
    svcCloseHandle(lp.reslimit); /* the process holds it */
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: CreateProcess: 0x%x", rc);
        return INVALID_HANDLE;
    }
    virtmemLock();
    void *w = virtmemFindCodeMemory(LEND_STUB_PAGE, LEND_STUB_PAGE);
    rc = w ? svcMapProcessMemory(w, proc, LEND_CODE, LEND_STUB_PAGE)
           : MAKERESULT(Module_Libnx, LibnxError_OutOfMemory);
    virtmemUnlock();
    if (R_SUCCEEDED(rc)) {
        const size_t len = (size_t)(o2n_lend_stub_end - o2n_lend_stub);
        memset(w, 0, LEND_STUB_PAGE);
        memcpy(w, o2n_lend_stub, len);
        memcpy((uint8_t *)w + (o2n_lend_params - o2n_lend_stub), p, sizeof(*p));
        armDCacheFlush(w, LEND_STUB_PAGE);
        rc = svcUnmapProcessMemory(w, proc, LEND_CODE, LEND_STUB_PAGE);
    }
    if (R_SUCCEEDED(rc)) {
        rc = svcSetProcessMemoryPermission(proc, LEND_CODE, LEND_STUB_PAGE, Perm_Rx);
    }
    if (R_SUCCEEDED(rc)) {
        rc = svcStartProcess(proc, 44, 3, 0x4000);
    }
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: starting the helper process: 0x%x", rc);
        svcCloseHandle(proc);
        return INVALID_HANDLE;
    }
    return proc;
}

/* The next message of the helper: its piece, result and handle. */
static Result next_piece(Handle session, bool answer, uint32_t *idx, uint32_t *rc, Handle *h)
{
    uint32_t *m = armGetTls();
    memset(m, 0, 0x100);
    s32 at = -1;
    Result r = svcReplyAndReceive(&at, &session, 1, answer ? session : INVALID_HANDLE,
                                  LEND_WAIT_NS);
    if (R_FAILED(r)) {
        return r;
    }
    *h = m[3];
    *idx = m[4];
    *rc = m[5];
    return 0;
}

static uint64_t take_pieces(Handle session, const O2nLendPlace *pl, uint32_t n)
{
    O2nCommit *c = &g_o2n_commit;
    uint64_t got = 0;
    for (uint32_t k = 0; k <= n; k++) {
        uint32_t idx = 0, rc = 0;
        Handle h = INVALID_HANDLE;
        Result r = next_piece(session, k != 0, &idx, &rc, &h);
        if (R_FAILED(r) || rc || idx != k) {
            O2N_ERR("menu memory: piece %u of %u: 0x%x, the helper says 0x%x at %u", k, n, r, rc,
                    idx);
            return got;
        }
        if (k == n) {
            break; /* its last request stays unanswered */
        }
        const uint64_t g = c->base + pl[k].at;
        r = svcMapTransferMemory(h, (void *)(uintptr_t)g, pl[k].size, Perm_None);
        svcCloseHandle(h);
        if (R_FAILED(r)) {
            O2N_ERR("menu memory: [0x%lx, +0x%lx) of the lazy heap: 0x%x",
                    (unsigned long)pl[k].at, (unsigned long)pl[k].size, r);
            continue;
        }
        /* Whole chunks only: one at an edge is filled up by its first fault
           (heapalias.c show_pieces). */
        const uint64_t ch = 1ull << c->shift;
        for (uint64_t a = (pl[k].at + ch - 1) & ~(ch - 1); a + ch <= pl[k].at + pl[k].size;
             a += ch) {
            o2n_commit_mark(c, a >> c->shift);
        }
        g_lent[g_lent_n].lo = g;
        g_lent[g_lent_n++].hi = g + pl[k].size;
        got += pl[k].size;
        O2N_INFO("menu memory: [0x%lx, +%lu MiB) of the lazy heap lies in the menus' memory",
                 (unsigned long)pl[k].at, (unsigned long)(pl[k].size >> 20));
    }
    return got;
}

/* The kernel forgets a port's name only once its server side is closed, and
   keeps it after the process otherwise. */
static void drop_name(Handle port)
{
    if (port != INVALID_HANDLE) {
        svcCloseHandle(port);
    }
    Handle none = INVALID_HANDLE;
    svcManageNamedPort(&none, LEND_NAME, 0);
}

uint64_t o2n_lend_start(const O2nLendPlace *places, uint32_t n)
{
    const O2nCommit *c = &g_o2n_commit;
    u64 total = 0, used = 0;
    if (!n || n > O2N_LEND_MAX || !c->bitmap || c->shift != 16) {
        return 0;
    }
    if (R_FAILED(svcGetSystemInfo(&total, 0, INVALID_HANDLE, LEND_POOL)) ||
        R_FAILED(svcGetSystemInfo(&used, 1, INVALID_HANDLE, LEND_POOL))) {
        O2N_ERR("menu memory: the menus' pool cannot be read");
        return 0;
    }
    LendParams p = {0};
    uint64_t sum = 0;
    for (uint32_t i = 0; i < n; i++) {
        const O2nLendPlace *q = &places[i];
        if (!q->size || ((q->at | q->size) & 0xFFF) || q->at >= c->cap ||
            q->size > c->cap - q->at) {
            O2N_ERR("menu memory: place %u is not inside the lazy heap", i);
            return 0;
        }
        /* The heap comes in steps of 2 MiB. */
        const uint64_t with = (sum + q->size + 0x1FFFFF) & ~0x1FFFFFull;
        if (used + with + LEND_LEAVE > total) {
            O2N_INFO("menu memory: only %u of %u places: the menus use %lu of %lu MiB", i, n,
                     (unsigned long)(used >> 20), (unsigned long)(total >> 20));
            n = i;
            break;
        }
        sum += q->size;
        p.size[i] = q->size;
    }
    if (!n) {
        return 0;
    }
    p.heap = (sum + 0x1FFFFF) & ~0x1FFFFFull;
    p.n = n;

    Handle port = INVALID_HANDLE, session = INVALID_HANDLE;
    drop_name(INVALID_HANDLE); /* one a start that ended early left */
    Result rc = svcManageNamedPort(&port, LEND_NAME, 1);
    if (R_FAILED(rc)) {
        O2N_ERR("menu memory: port: 0x%x", rc);
        return 0;
    }
    Handle proc = make_process(&p);
    if (proc != INVALID_HANDLE) {
        s32 at = -1;
        rc = svcWaitSynchronization(&at, &port, 1, LEND_WAIT_NS);
        if (R_SUCCEEDED(rc)) {
            rc = svcAcceptSession(&session, port);
        }
        if (R_FAILED(rc)) {
            O2N_ERR("menu memory: the helper did not connect: 0x%x", rc);
            svcTerminateProcess(proc);
            session = INVALID_HANDLE;
        }
        svcCloseHandle(proc);
    }
    drop_name(port);
    if (session == INVALID_HANDLE) {
        return 0;
    }
    /* Kept open for the life of the game: the helper lives as long. */
    g_o2n_lent = take_pieces(session, places, n);
    if (!g_o2n_lent) {
        svcCloseHandle(session);
    }
    u64 after = 0;
    svcGetSystemInfo(&after, 1, INVALID_HANDLE, LEND_POOL);
    O2N_INFO("menu memory: %lu MiB lent to the game; the menus' pool: %lu MiB used before, %lu "
             "now, of %lu",
             (unsigned long)(g_o2n_lent >> 20), (unsigned long)(used >> 20),
             (unsigned long)(after >> 20), (unsigned long)(total >> 20));
    return g_o2n_lent;
}
