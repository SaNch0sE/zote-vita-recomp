/* zoe_pad.h - the Vita's buttons, sticks and touch panels as a DualShock 2 (docs/zoe/04-controls.md). */
#ifndef ZOE_PAD_H
#define ZOE_PAD_H
#include <stdint.h>

/* both pads number their buttons alike; the Vita's L and R come as L2 and R2 */
enum { DS2_L3 = 2, DS2_R3 = 4, DS2_L2 = 0x100, DS2_R2 = 0x200, DS2_L1 = 0x400, DS2_R1 = 0x800 };
typedef struct { int n, x[8], y[8]; } ZoeTouch;
typedef struct { int x0, y0, x1, y1; } ZoePanel;         /* the part of a panel that feels, both ends included */

ZoePanel zoe_pad_guard(const ZoePanel *rear, int hardware);      /* the part of the rear panel that guards; hardware: the system's code for the console, -1 unknown */
uint16_t zoe_pad_buttons(uint32_t vita, const ZoeTouch *front, const ZoePanel *pf, const ZoeTouch *rear, const ZoePanel *guard);
void zoe_pad_stick(uint8_t s[2], int dead);              /* x, y; dead: that far from the middle counts as the middle */
#endif
