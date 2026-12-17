/* pad_core.c - see pad_core.h. Semantics: see docs.
 * PAD_MUTANT (negative controls only, never a release build):
 *   1 pressure RIGHT/LEFT swapped, 2 no suppress on regain, 3 ds2 busy 1 frame. */
#include <string.h>
#include "pad_core.h"

#ifndef PAD_MUTANT
#define PAD_MUTANT 0
#endif

#define PAD_K_INVALID 4
#if PAD_MUTANT == 3
#define PAD_BUSY_FRAMES 1u
#else
#define PAD_BUSY_FRAMES 2u
#endif
#define PAD_FINDPAD_FRAMES 2u

enum { ST_DISCONN = 0, ST_FINDPAD = 1, ST_EXECCMD = 5, ST_STABLE = 6 };

static const struct { uint32_t host; uint16_t ds2; } MAP[] = {
    {PAD_H_SELECT, PAD_D_SELECT},     {PAD_H_L3, PAD_D_L3},           {PAD_H_R3, PAD_D_R3},
    {PAD_H_START, PAD_D_START},       {PAD_H_UP, PAD_D_UP},           {PAD_H_RIGHT, PAD_D_RIGHT},
    {PAD_H_DOWN, PAD_D_DOWN},         {PAD_H_LEFT, PAD_D_LEFT},       {PAD_H_LTRIGGER, PAD_D_L1},
    {PAD_H_RTRIGGER, PAD_D_R1},       {PAD_H_L1, PAD_D_L1},           {PAD_H_R1, PAD_D_R1},
    {PAD_H_TRIANGLE, PAD_D_TRIANGLE}, {PAD_H_CIRCLE, PAD_D_CIRCLE},   {PAD_H_CROSS, PAD_D_CROSS},
    {PAD_H_SQUARE, PAD_D_SQUARE},     {PAD_H_REAR_TL, PAD_D_L2},      {PAD_H_REAR_TR, PAD_D_R2},
    {PAD_H_REAR_BL, PAD_D_L3},        {PAD_H_REAR_BR, PAD_D_R3},
};

/* pressure bytes [8..19] */
static const uint16_t PRESS[12] = {
#if PAD_MUTANT == 1
    PAD_D_LEFT, PAD_D_RIGHT,
#else
    PAD_D_RIGHT, PAD_D_LEFT,
#endif
    PAD_D_UP, PAD_D_DOWN, PAD_D_TRIANGLE, PAD_D_CIRCLE, PAD_D_CROSS, PAD_D_SQUARE,
    PAD_D_L1, PAD_D_R1, PAD_D_L2, PAD_D_R2,
};

static void neutral(PadCore *p)
{
    p->mask = 0;
    memset(p->sticks, 128, sizeof p->sticks);
}

void pad_init(PadCore *p, int profile, int dz)
{
    memset(p, 0, sizeof *p);
    p->profile = profile;
    p->dz = dz;
    neutral(p);
    p->mode = PAD_MODE_DIGITAL;
    p->pending = PAD_MODE_NONE;
}

uint16_t pad_map_host(uint32_t b)
{
    uint16_t m = 0;
    for (unsigned i = 0; i < sizeof MAP / sizeof MAP[0]; i++)
        if (b & MAP[i].host) m = (uint16_t)(m | MAP[i].ds2);
    return m;
}

static uint8_t dzv(const PadCore *p, uint8_t v)
{
    int d = (int)v - 128;
    if (d < 0) d = -d;
    return d <= p->dz ? 128 : v;
}

void pad_frame(PadCore *p, uint32_t buttons, const uint8_t s[4], int valid, int focus)
{
    p->t++;
    if (!focus) {
        neutral(p);
        p->invalid_run = 0;
        p->regain_pending = 1;
        return;
    }
    if (valid) {
        uint16_t m = pad_map_host(buttons);
        if (p->regain_pending) {
#if PAD_MUTANT != 2
            p->suppress = m;
#endif
            p->regain_pending = 0;
        }
        p->invalid_run = 0;
        p->suppress &= m;
        p->mask = (uint16_t)(m & (uint16_t)~p->suppress);
        p->sticks[0] = dzv(p, s[2]);  /* RX */
        p->sticks[1] = dzv(p, s[3]);  /* RY */
        p->sticks[2] = dzv(p, s[0]);  /* LX */
        p->sticks[3] = dzv(p, s[1]);  /* LY */
    } else {
        p->invalid_run++;
        if (p->invalid_run > PAD_K_INVALID) neutral(p);
    }
}

static int is_pad(int port, int slot) { return port == 0 && slot == 0; }

static void apply_pending(PadCore *p)
{
    if (p->profile == PAD_PROFILE_DS2 && p->pending != PAD_MODE_NONE && p->t >= p->busy_until) {
        p->mode = p->pending;
        p->pending = PAD_MODE_NONE;
    }
}

static int ds2_state(const PadCore *p, int port, int slot)
{
    if (!is_pad(port, slot) || !p->opened) return ST_DISCONN;
    if (p->t - p->open_t < PAD_FINDPAD_FRAMES) return ST_FINDPAD;
    if (p->pending != PAD_MODE_NONE) return ST_EXECCMD;
    return ST_STABLE;
}

static int accept(PadCore *p, int port, int slot, int target)
{
    if (is_pad(port, slot) && p->opened && ds2_state(p, port, slot) == ST_STABLE) {
        p->pending = target;
        p->busy_until = p->t + PAD_BUSY_FRAMES;
        return 1;
    }
    return 0;
}

int pad_open(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return 1;
    apply_pending(p);
    if (is_pad(port, slot)) {
        if (p->opened) return 0;
        p->opened = 1;
        p->open_t = p->t;
        p->mode = PAD_MODE_DIGITAL;
        p->pending = PAD_MODE_NONE;
    }
    return 1;
}

int pad_close(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return 1;
    apply_pending(p);
    if (is_pad(port, slot) && p->opened) {
        p->opened = 0;
        p->pending = PAD_MODE_NONE;
        return 1;
    }
    return 0;
}

int pad_state(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return is_pad(port, slot) ? ST_STABLE : ST_DISCONN;
    apply_pending(p);
    return ds2_state(p, port, slot);
}

int pad_req_state(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return 0;
    apply_pending(p);
    return (is_pad(port, slot) && p->opened && p->pending != PAD_MODE_NONE) ? 2 : 0;
}

int pad_set_main_mode(PadCore *p, int port, int slot, int offs, int lock)
{
    (void)lock;
    if (p->profile == PAD_PROFILE_LEGACY) return 1;
    apply_pending(p);
    if (offs == 0) return accept(p, port, slot, PAD_MODE_DIGITAL);
    if (offs == 1) return accept(p, port, slot, PAD_MODE_ANALOG);
    return 0;
}

int pad_enter_press(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return 1;
    apply_pending(p);
    if (p->mode != PAD_MODE_ANALOG) return 0;
    return accept(p, port, slot, PAD_MODE_PRESSURE);
}

int pad_exit_press(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return 1;
    apply_pending(p);
    if (p->mode != PAD_MODE_PRESSURE) return 0;
    return accept(p, port, slot, PAD_MODE_ANALOG);
}

int pad_info_press(PadCore *p, int port, int slot)
{
    if (p->profile == PAD_PROFILE_LEGACY) return 0;
    apply_pending(p);
    return (is_pad(port, slot) && p->opened) ? 1 : 0;
}

static int mode_table(int offs)
{
    switch (offs) {
    case -1: return 2;
    case 0: return 4;
    case 1: return 7;
    default: return 0;
    }
}

int pad_info_mode(PadCore *p, int port, int slot, int term, int offs)
{
    if (p->profile == PAD_PROFILE_LEGACY) {
        switch (term) {
        case 1: case 2: return 7;
        case 3: return 1;
        case 4: return mode_table(offs);
        default: return 0;
        }
    }
    apply_pending(p);
    if (!(is_pad(port, slot) && p->opened)) return 0;
    switch (term) {
    case 1: case 2: return p->mode == PAD_MODE_DIGITAL ? 4 : 7;
    case 3: return p->mode == PAD_MODE_DIGITAL ? 0 : 1;
    case 4: return mode_table(offs);
    default: return 0;
    }
}

int pad_read(PadCore *p, int port, int slot, uint8_t out[32])
{
    uint8_t d[32];
    int mode;
    if (p->profile == PAD_PROFILE_LEGACY) {
        if (!is_pad(port, slot)) return 0;
        mode = PAD_MODE_ANALOG;
    } else {
        apply_pending(p);
        int st = ds2_state(p, port, slot);
        if (st != ST_EXECCMD && st != ST_STABLE) return 0;
        mode = p->mode;
    }
    memset(d, 0, sizeof d);
    d[1] = mode == PAD_MODE_DIGITAL ? 0x41 : mode == PAD_MODE_ANALOG ? 0x73 : 0x79;
    uint16_t inv = (uint16_t)~p->mask;
    d[2] = (uint8_t)(inv & 0xFF);
    d[3] = (uint8_t)(inv >> 8);
    if (mode != PAD_MODE_DIGITAL) memcpy(d + 4, p->sticks, 4);
    if (mode == PAD_MODE_PRESSURE)
        for (int i = 0; i < 12; i++) d[8 + i] = (p->mask & PRESS[i]) ? 0xFF : 0x00;
    memcpy(out, d, 32);
    return 32;
}
