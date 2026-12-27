/* pace.h - the game's clock against the real one. Knows nothing of the Vita: tests/test_pace.py runs it on the PC.
 *
 * Sound runs in real time, the game's time only as fast as its frames. The game holds the next piece of a voice back while
 * the voice is more than 100 ms ahead of its frames, so time lost must be made up: frames that need less than their
 * 20 ms follow each other without waiting until the two agree again. After a long stop (loading) that would be seen as a rush,
 * so there the clock starts anew. */
#ifndef PACE_H
#define PACE_H
#include <stdint.h>
#define PACE_GIVE_UP 300000                              /* us */

typedef struct { int64_t base; int running; uint32_t given_up; } Pace;

/* both in us; returns how long to wait */
static inline int64_t pace_wait(Pace *p, int64_t now, int64_t game)
{
    if (!p->running) { p->running = 1; p->base = now - game; }
    int64_t late = now - (game + p->base);
    if (late > PACE_GIVE_UP) { p->base += late; p->given_up++; return 0; }
    return late < 0 ? -late : 0;
}
/* how late the game is; 0 after a stop so long that the clock is about to start anew */
static inline int64_t pace_late(const Pace *p, int64_t now, int64_t game)
{
    int64_t late = p->running ? now - (game + p->base) : 0;
    return late > 0 && late <= PACE_GIVE_UP ? late : 0;
}
#endif
