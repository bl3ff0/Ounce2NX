#ifndef O2N_HUSH_H
#define O2N_HUSH_H

#include <stdbool.h>
#include <stdint.h>

/* o2n-local: no other thread of the game runs for a moment.
 *
 * svcMapPhysicalMemory shows a page as soon as it is mapped, and it reads zero
 * until its data is copied in. Another thread that reads it in between goes on
 * with zeros. The heap's chunks are filled out of sight (o2n/heapalias.h); the
 * memory the game maps itself lies where the kernel allows no such alias, so
 * the other cores wait instead: a helper thread on each, above the game's
 * threads, spins from the map to the last word filled (tens of microseconds),
 * and the thread that fills goes above those of its own core.
 *
 * Bounded both ways: who asks waits O2N_HUSH_ASK_US at most for the helpers,
 * and a helper gives its core back after O2N_HUSH_HOLD_US, whatever happens.
 * No lock of the runtime may be taken between the two calls. */
#define O2N_HUSH_ASK_US 150u
#define O2N_HUSH_HOLD_US 500u

bool o2n_hush_start(void);
void o2n_hush(void);      /* any thread, the exception entry too; not nested */
bool o2n_hush_held(void); /* between the two: every other core still waits */
void o2n_unhush(void);

/* Off and on again while the game does not run (the self-test's control). */
void o2n_hush_enable(bool on);

typedef struct {
    uint64_t n, missed, again; /* times, those not all cores waited, tries made again */
    uint64_t ns, longest;      /* held */
    uint64_t out[4];           /* tries a core did not come in for, by core */
} O2nHushStat;
extern O2nHushStat g_o2n_hush_stat;

#endif
