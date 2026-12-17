/* life_core.c - see life_core.h.
 * LIFE_MUTANT (negative controls only): 1 game time from W, 2 no step cap, 3 resume clears SYS_INACTIVE,
 * 4 activate after QUIT reactivates. */
#include <string.h>
#include "life_core.h"

#ifndef LIFE_MUTANT
#define LIFE_MUTANT 0
#endif

void life_init(LifeCore *l) { memset(l, 0, sizeof *l); }

int life_active(const LifeCore *l) { return l->reasons == 0 && !l->quit && !l->failure; }

static void fill(const LifeCore *l, LifeOut *o)
{
    int a = life_active(l);
    o->run = a;
    o->pad_focus = a;
    o->audio_mute = !a;
    o->mc_new_tx = a;
}

void life_event(LifeCore *l, int ev, LifeOut *o)
{
    int was = life_active(l);
    const char *cleanup = 0;
    switch (ev) {
    case LIFE_EV_DEACTIVATE: l->reasons |= LIFE_R_INACTIVE; break;
    case LIFE_EV_ACTIVATE:
        l->reasons &= ~LIFE_R_INACTIVE;
#if LIFE_MUTANT == 4
        l->quit = 0;
#endif
        break;
    case LIFE_EV_SUSPEND: l->reasons |= LIFE_R_SUSPEND; break;
    case LIFE_EV_RESUME:
        l->reasons &= ~LIFE_R_SUSPEND;
#if LIFE_MUTANT == 3
        l->reasons &= ~LIFE_R_INACTIVE;
#endif
        break;
    case LIFE_EV_UPAUSE: l->reasons |= LIFE_R_UPAUSE; break;
    case LIFE_EV_URESUME: l->reasons &= ~LIFE_R_UPAUSE; break;
    case LIFE_EV_QUIT:
        l->quit = 1;
        if (!l->cleaned) { l->cleaned = 1; cleanup = "audio_stop,mc_close,gfx_release,exit"; }
        break;
    case LIFE_EV_FAIL:
        l->failure = 1;
        if (!l->cleaned) { l->cleaned = 1; cleanup = "report,audio_stop,mc_close,gfx_release,exit"; }
        break;
    default: break;
    }
    if (was && !life_active(l)) l->gen++;
    fill(l, o);
    o->vb = 0;
    o->gap = 0;
    o->cleanup = cleanup;
}

int life_step(LifeCore *l, uint64_t p, uint64_t w, LifeOut *o)
{
    uint64_t pp = l->have_prev ? l->p_prev : 0, wp = l->have_prev ? l->w_prev : 0;
    if (p < pp || w < wp) return -1;
    uint64_t dp = p - pp, dw = w - wp;
    l->p_prev = p;
    l->w_prev = w;
    l->have_prev = 1;
    uint32_t vb = 0;
    if (life_active(l)) {
#if LIFE_MUTANT == 1
        uint64_t d = dw;
#else
        uint64_t d = dp;
#endif
#if LIFE_MUTANT != 2
        if (d > LIFE_MAX_STEP_US) d = LIFE_MAX_STEP_US;
#endif
        l->game_us += d;
        uint64_t due = l->game_us / LIFE_VBLANK_US - l->delivered_total;
        uint64_t deliver = due < LIFE_MAX_VBLANKS ? due : LIFE_MAX_VBLANKS;
        l->forgiven += due - deliver;
        l->delivered_total += due;
        vb = (uint32_t)deliver;
    }
    fill(l, o);
    o->vb = vb;
    o->gap = (int64_t)(dw - dp);
    o->cleanup = 0;
    return 0;
}
