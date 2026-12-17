/* life_core.h - lifecycle policy model (C99, no OS calls). Semantics: see docs. */
#ifndef LIFE_CORE_H
#define LIFE_CORE_H

#include <stdint.h>

#define LIFE_R_INACTIVE 1u
#define LIFE_R_SUSPEND 2u
#define LIFE_R_UPAUSE 4u
#define LIFE_VBLANK_US 20000u
#define LIFE_MAX_STEP_US 100000u
#define LIFE_MAX_VBLANKS 3u

enum { LIFE_EV_DEACTIVATE, LIFE_EV_ACTIVATE, LIFE_EV_SUSPEND, LIFE_EV_RESUME, LIFE_EV_UPAUSE, LIFE_EV_URESUME,
       LIFE_EV_QUIT, LIFE_EV_FAIL };

typedef struct {
    uint32_t reasons;
    int quit, failure;
    int have_prev;
    uint64_t p_prev, w_prev;
    uint64_t game_us;
    uint64_t delivered_total;
    uint64_t forgiven;
    uint32_t gen;
    int cleaned;
} LifeCore;

typedef struct {
    int run, pad_focus, audio_mute, mc_new_tx;
    uint32_t vb;                 /* vblanks delivered by this step */
    int64_t gap;                 /* dW - dP of this step */
    const char *cleanup;         /* non-NULL only on the op that triggers it */
} LifeOut;

void life_init(LifeCore *l);
int life_active(const LifeCore *l);
void life_event(LifeCore *l, int ev, LifeOut *o);
/* returns 0, or -1 when P or W went backwards (state unchanged) */
int life_step(LifeCore *l, uint64_t p_us, uint64_t w_us, LifeOut *o);

#endif
