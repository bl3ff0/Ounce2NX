/* o2n-local: see o2n/hush.h. */

#include "o2n/hush.h"

#include <switch.h>

#include "o2n/log.h"

#define CORES 4u
#define PRIO 24 /* the title's highest */
/* The helpers: above every thread of the game and of the runtime's services,
   one below the thread that asks. A thread that they stopped inside the
   kernel, with the lock the map needs, inherits the asking thread's priority
   and so runs on until it lets go of it. */
#define HELPER_PRIO (PRIO + 1)

typedef struct {
    _Alignas(64) uint32_t go; /* the last time asked for */
    _Alignas(64) uint32_t in; /* the time its helper holds the core for, or 0 */
    uint32_t core;
    Thread t;
} Hand;

static Hand g_hand[CORES];
static _Alignas(64) uint32_t g_over; /* the last time that is over */
static _Alignas(64) uint32_t g_lock;
static uint32_t g_gen, g_cpu, g_on, g_use;
static int32_t g_prio; /* of the thread that asked, to be given back */
static uint64_t g_t0;
O2nHushStat g_o2n_hush_stat;

static void hand_main(void *arg)
{
    Hand *h = arg;
    uint32_t seen = 0;
    const uint64_t hold = armNsToTicks(O2N_HUSH_HOLD_US * 1000ull);
    for (;;) {
        const uint32_t g = __atomic_load_n(&h->go, __ATOMIC_ACQUIRE);
        if (g == seen) {
            svcWaitForAddress(&h->go, ArbitrationType_WaitIfEqual, (s32)seen, -1);
            continue;
        }
        seen = g;
        const uint64_t end = armGetSystemTick() + hold;
        __atomic_store_n(&h->in, g, __ATOMIC_SEQ_CST);
        while ((int32_t)(__atomic_load_n(&g_over, __ATOMIC_ACQUIRE) - g) < 0 &&
               armGetSystemTick() < end) {
            __asm__ volatile("yield");
        }
        __atomic_store_n(&h->in, 0, __ATOMIC_SEQ_CST);
    }
}

bool o2n_hush_start(void)
{
    if (g_on) {
        return true;
    }
    for (uint32_t c = 0; c < CORES; c++) {
        Hand *h = &g_hand[c];
        h->core = c;
        Result rc = threadCreate(&h->t, hand_main, h, NULL, 0x1000, HELPER_PRIO, (int)c);
        if (R_SUCCEEDED(rc)) {
            rc = threadStart(&h->t);
        }
        if (R_FAILED(rc)) {
            O2N_ERR("hush: helper of core %u: 0x%x", c, rc);
            return false; /* those that run wait for good */
        }
    }
    __atomic_store_n(&g_use, 1, __ATOMIC_RELEASE);
    __atomic_store_n(&g_on, 1, __ATOMIC_RELEASE);
    return true;
}

void o2n_hush_enable(bool on)
{
    __atomic_store_n(&g_use, on, __ATOMIC_RELEASE);
}

static bool in_all(uint32_t cpu, uint32_t g)
{
    for (uint32_t c = 0; c < CORES; c++) {
        if (c != cpu && __atomic_load_n(&g_hand[c].in, __ATOMIC_ACQUIRE) != g) {
            return false;
        }
    }
    return true;
}

/* One try. False: a core did not come in. Mostly it runs a thread of the system
   or one of the runtime's own at PRIO, and none of the game's comes before the
   helper there; only a thread inside one of the SDK's critical sections, which
   keeps its core to itself, still runs. */
static bool ask(uint32_t cpu)
{
    uint32_t g = g_gen + 1;
    g += !g;
    __atomic_store_n(&g_gen, g, __ATOMIC_RELEASE);
    for (uint32_t c = 0; c < CORES; c++) {
        if (c != cpu) {
            __atomic_store_n(&g_hand[c].go, g, __ATOMIC_SEQ_CST);
            svcSignalToAddress(&g_hand[c].go, SignalType_Signal, 0, 1);
        }
    }
    const uint64_t end = armGetSystemTick() + armNsToTicks(O2N_HUSH_ASK_US * 1000ull);
    while (!in_all(cpu, g)) {
        if (armGetSystemTick() >= end) {
            return false;
        }
        __asm__ volatile("yield");
    }
    return true;
}

void o2n_hush(void)
{
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    while (__atomic_exchange_n(&g_lock, 1, __ATOMIC_ACQUIRE)) {
        svcSleepThread(20000);
    }
    g_cpu = CORES;
    if (!__atomic_load_n(&g_use, __ATOMIC_ACQUIRE)) {
        return;
    }
    /* On this core no other thread of the game runs either: this one goes
       above them. */
    if (R_FAILED(svcGetThreadPriority(&g_prio, CUR_THREAD_HANDLE)) || g_prio <= PRIO ||
        R_FAILED(svcSetThreadPriority(CUR_THREAD_HANDLE, PRIO))) {
        g_prio = 0;
    }
    for (uint32_t n = 0;; n++) {
        const uint32_t cpu = svcGetCurrentProcessorNumber();
        g_t0 = armGetSystemTick();
        const bool all = ask(cpu);
        for (uint32_t c = 0; !all && c < CORES; c++) {
            g_o2n_hush_stat.out[c] +=
                c != cpu && __atomic_load_n(&g_hand[c].in, __ATOMIC_ACQUIRE) != g_gen;
        }
        if (all || n == 2) {
            g_cpu = cpu;
            return;
        }
        __atomic_store_n(&g_over, g_gen, __ATOMIC_RELEASE);
        g_o2n_hush_stat.again++;
        svcSleepThread(30000);
    }
}

bool o2n_hush_held(void)
{
    return g_cpu < CORES && svcGetCurrentProcessorNumber() == g_cpu && in_all(g_cpu, g_gen);
}

void o2n_unhush(void)
{
    if (!__atomic_load_n(&g_on, __ATOMIC_ACQUIRE)) {
        return;
    }
    int32_t back = 0;
    if (g_cpu < CORES) {
        const bool all = o2n_hush_held();
        __atomic_store_n(&g_over, g_gen, __ATOMIC_RELEASE);
        const uint64_t ns = armTicksToNs(armGetSystemTick() - g_t0);
        g_o2n_hush_stat.n++;
        g_o2n_hush_stat.missed += !all;
        g_o2n_hush_stat.ns += ns;
        g_o2n_hush_stat.longest = ns > g_o2n_hush_stat.longest ? ns : g_o2n_hush_stat.longest;
        back = g_prio;
    }
    __atomic_store_n(&g_lock, 0, __ATOMIC_RELEASE);
    if (back) {
        svcSetThreadPriority(CUR_THREAD_HANDLE, (u32)back);
    }
}
