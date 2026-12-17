/* svc_pad.h - pad: SceCtrl sample + rear touch -> DS2 mask for hle_plat_pad_read. */
#ifndef SVC_PAD_H
#define SVC_PAD_H

#include <stdint.h>
#include "pad_core.h"

#define SVC_CTRL_INTERCEPTED 0x00010000u

typedef struct { uint32_t buttons; uint8_t lx, ly, rx, ry; int valid; } SvcCtrlSample;
typedef struct { int n; int x[8], y[8]; } SvcTouchSample;
typedef struct { int min_x, min_y, max_x, max_y; } SvcPanel;

uint32_t svc_pad_rear_bits(const SvcTouchSample *t, const SvcPanel *p);
/* one guest frame: returns the DS2 active-high mask, sticks[] = RX, RY, LX, LY */
uint16_t svc_pad_compose(PadCore *core, const SvcCtrlSample *s, uint32_t rear_bits, int focus, uint8_t sticks[4]);

#ifdef __vita__
void svc_pad_vita_init(void);
void svc_pad_set_focus(int focus);                     /* from svc_life */
uint32_t svc_pad_last_buttons(void);                   /* raw SceCtrl buttons of the last sample (INTERCEPTED) */
/* body for hle_plat_pad_read: samples once per guest frame (hle_frame) */
uint16_t svc_pad_vita_read(uint8_t sticks[4]);
#endif

#endif
