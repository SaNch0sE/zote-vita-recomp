/* zoe_pad.c - see zoe_pad.h. The upper part knows nothing of the Vita: tests/test_zoe_pad.py runs it on the PC. */
#include <math.h>
#include "zoe_pad.h"

/* PCH-1000 (OLED): fingers hold the console by its large rear panel, so only the middle guards, 3/5 of each side. PCH-2000: all of the smaller
 * panel. Any other: 2/3. The third byte of the code is the board: 40 and 60 the first model, 80 and 82 the second (docs/zoe/04-controls.md). */
ZoePanel zoe_pad_guard(const ZoePanel *p, int hardware)
{
    int board = hardware == -1 ? 0 : hardware >> 16 & 0xFF, w = p->x1 - p->x0 + 1, h = p->y1 - p->y0 + 1, of = 1, all = 1;
    if (board == 0x40 || board == 0x60) { of = 3; all = 5; }
    else if (board != 0x80 && board != 0x82) { of = 2; all = 3; }
    int x = w * (all - of) / (2 * all), y = h * (all - of) / (2 * all);
    return (ZoePanel){p->x0 + x, p->y0 + y, p->x1 - x, p->y1 - y};
}

uint16_t zoe_pad_buttons(uint32_t vita, const ZoeTouch *front, const ZoePanel *pf, const ZoeTouch *rear, const ZoePanel *g)
{
    if (vita & 0x10000) return 0;                        /* the system has the buttons: the PS button is down, or a dialog is open */
    uint32_t b = vita & 0xFFFF;
    int w = pf->x1 - pf->x0 + 1, h = pf->y1 - pf->y0 + 1;
    for (int i = 0; i < front->n; i++) {
        int x = front->x[i] - pf->x0, y = front->y[i] - pf->y0;
        if (3 * x < w) b |= DS2_L1;                      /* left third: the thumb comes off the stick, so stop and let go of the target */
        else if (3 * x >= 2 * w) b |= 2 * y < h ? DS2_L3 : DS2_R3;
    }
    for (int i = 0; i < rear->n; i++)
        if (rear->x[i] >= g->x0 && rear->x[i] <= g->x1 && rear->y[i] >= g->y0 && rear->y[i] <= g->y1) b |= DS2_R1;
    return (uint16_t)b;
}

void zoe_pad_stick(uint8_t s[2], int dead)
{
    float x = (float)s[0] - 128, y = (float)s[1] - 128, r = sqrtf(x * x + y * y);
    if (r <= (float)dead) { s[0] = s[1] = 128; return; }
    float k = (r - (float)dead) / (127 - (float)dead) * 127 / r;        /* from 0 at the edge of the dead part, so that slow stays possible */
    if (r > 127) k = 1;
    x = 128 + x * k; y = 128 + y * k;
    s[0] = (uint8_t)(x < 0 ? 0 : x > 255 ? 255 : x + .5f); s[1] = (uint8_t)(y < 0 ? 0 : y > 255 ? 255 : y + .5f);
}

#ifdef __vita__
#include <psp2/ctrl.h>
#include <psp2/touch.h>
#include <string.h>
#include "hle.h"

static ZoePanel panel[2], guard;                         /* front, rear */
int _vshSysconGetHardwareInfo(uint8_t info[4]);          /* SceVshBridge; linked weakly: where it is missing, the call fails */
static void touch(int port, ZoeTouch *t)
{
    SceTouchData d;
    memset(&d, 0, sizeof d);
    t->n = 0;
    if (sceTouchPeek((SceUInt32)port, &d, 1) <= 0) return;
    for (unsigned i = 0; i < d.reportNum && i < 8; i++) { t->x[i] = d.report[i].x; t->y[i] = d.report[i].y; t->n++; }
}
uint16_t hle_live_pad(uint8_t sticks[4])                 /* right x, right y, left x, left y */
{
    static int ready;
    if (!ready) {
        ready = 1;
        sceCtrlSetSamplingMode(SCE_CTRL_MODE_ANALOG_WIDE);
        for (int p = 0; p < 2; p++) {
            SceTouchPanelInfo i;
            memset(&i, 0, sizeof i);
            sceTouchSetSamplingState((SceUInt32)p, SCE_TOUCH_SAMPLING_STATE_START);
            int r = sceTouchGetPanelInfo((SceUInt32)p, &i);
            if (r >= 0 && i.maxAaX > i.minAaX && i.maxAaY > i.minAaY) panel[p] = (ZoePanel){i.minAaX, i.minAaY, i.maxAaX, i.maxAaY};
            else panel[p] = p ? (ZoePanel){0, 108, 1919, 889} : (ZoePanel){0, 0, 1919, 1087};
            LOG("pad: %s panel %d..%d x %d..%d (%08x)\n", p ? "rear" : "front", panel[p].x0, panel[p].x1, panel[p].y0, panel[p].y1, (unsigned)r);
        }
        uint8_t info[4] = {0};
        int r = _vshSysconGetHardwareInfo(info), code = r < 0 || !(info[0] | info[1] | info[2] | info[3]) ? -1 : (int)(info[0] | info[1] << 8 | info[2] << 16 | (uint32_t)info[3] << 24);
        guard = zoe_pad_guard(&panel[1], code);
        LOG("pad: hardware %08x (%08x): guard on %d..%d x %d..%d of the rear panel\n", (unsigned)code, (unsigned)r, guard.x0, guard.x1, guard.y0, guard.y1);
    }
    SceCtrlData c;
    memset(&c, 0, sizeof c);
    if (sceCtrlPeekBufferPositive(0, &c, 1) <= 0) return 0;
    SceCtrlData four;                                    /* a pad with four shoulder buttons: its own L2 and R2, which the call above leaves out */
    memset(&four, 0, sizeof four);
    if (!(c.buttons & 0x10000) && sceCtrlPeekBufferPositive2(0, &four, 1) > 0) c.buttons |= four.buttons & (DS2_L2 | DS2_R2);
    ZoeTouch f, b;
    touch(SCE_TOUCH_PORT_FRONT, &f); touch(SCE_TOUCH_PORT_BACK, &b);
    uint16_t m = zoe_pad_buttons(c.buttons, &f, &panel[0], &b, &guard);
    if (!(c.buttons & 0x10000)) {
        sticks[0] = c.rx; sticks[1] = c.ry; sticks[2] = c.lx; sticks[3] = c.ly;
        zoe_pad_stick(sticks, 20); zoe_pad_stick(sticks + 2, 20);
    }
    static uint16_t last;
    static uint8_t at[4] = {128, 128, 128, 128};
    static unsigned told;
    int moved = 0;
    for (int i = 0; i < 4; i++) if (sticks[i] > at[i] + 48 || sticks[i] + 48 < at[i]) moved = 1;
    if (moved) memcpy(at, sticks, 4);
    if ((m != last || moved) && told < 500) { told++; LOG("pad: %04x, sticks %02x,%02x %02x,%02x, touches %d front %d rear\n", m, sticks[2], sticks[3], sticks[0], sticks[1], f.n, b.n); }
    last = m;
    return m;
}
#endif
