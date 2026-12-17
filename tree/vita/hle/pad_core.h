/* pad_core.h - DualShock 2 libpad HLE core (pure C99, no OS calls).
 * Semantics: see docs. */
#ifndef PAD_CORE_H
#define PAD_CORE_H

#include <stdint.h>

enum { PAD_PROFILE_LEGACY = 0, PAD_PROFILE_DS2 = 1 };
enum { PAD_MODE_DIGITAL = 0, PAD_MODE_ANALOG = 1, PAD_MODE_PRESSURE = 2, PAD_MODE_NONE = -1 };

/* host input bits (SceCtrl values + own rear-touch quadrant bits) */
#define PAD_H_SELECT   0x00000001u
#define PAD_H_L3       0x00000002u
#define PAD_H_R3       0x00000004u
#define PAD_H_START    0x00000008u
#define PAD_H_UP       0x00000010u
#define PAD_H_RIGHT    0x00000020u
#define PAD_H_DOWN     0x00000040u
#define PAD_H_LEFT     0x00000080u
#define PAD_H_LTRIGGER 0x00000100u
#define PAD_H_RTRIGGER 0x00000200u
#define PAD_H_L1       0x00000400u
#define PAD_H_R1       0x00000800u
#define PAD_H_TRIANGLE 0x00001000u
#define PAD_H_CIRCLE   0x00002000u
#define PAD_H_CROSS    0x00004000u
#define PAD_H_SQUARE   0x00008000u
#define PAD_H_REAR_TL  0x01000000u
#define PAD_H_REAR_TR  0x02000000u
#define PAD_H_REAR_BL  0x04000000u
#define PAD_H_REAR_BR  0x08000000u

/* DS2 internal active-high mask bits */
#define PAD_D_SELECT   (1u << 0)
#define PAD_D_L3       (1u << 1)
#define PAD_D_R3       (1u << 2)
#define PAD_D_START    (1u << 3)
#define PAD_D_UP       (1u << 4)
#define PAD_D_RIGHT    (1u << 5)
#define PAD_D_DOWN     (1u << 6)
#define PAD_D_LEFT     (1u << 7)
#define PAD_D_L2       (1u << 8)
#define PAD_D_R2       (1u << 9)
#define PAD_D_L1       (1u << 10)
#define PAD_D_R1       (1u << 11)
#define PAD_D_TRIANGLE (1u << 12)
#define PAD_D_CIRCLE   (1u << 13)
#define PAD_D_CROSS    (1u << 14)
#define PAD_D_SQUARE   (1u << 15)

typedef struct {
    int profile;
    int dz;                    /* axial dead zone 0..127 */
    uint32_t t;                /* frames latched */
    /* latched output */
    uint16_t mask;             /* DS2 active-high */
    uint8_t sticks[4];         /* RX RY LX LY */
    /* ownership */
    uint16_t suppress;
    int invalid_run;
    int regain_pending;
    /* ds2 */
    int opened;
    uint32_t open_t;
    int mode;
    int pending;               /* PAD_MODE_NONE when none */
    uint32_t busy_until;
} PadCore;

void pad_init(PadCore *p, int profile, int dz);
uint16_t pad_map_host(uint32_t host_buttons);
void pad_frame(PadCore *p, uint32_t buttons, const uint8_t lxlyrxry[4], int valid, int focus);

int pad_open(PadCore *p, int port, int slot);
int pad_close(PadCore *p, int port, int slot);
int pad_state(PadCore *p, int port, int slot);
int pad_req_state(PadCore *p, int port, int slot);
int pad_set_main_mode(PadCore *p, int port, int slot, int offs, int lock);
int pad_enter_press(PadCore *p, int port, int slot);
int pad_exit_press(PadCore *p, int port, int slot);
int pad_info_press(PadCore *p, int port, int slot);
int pad_info_mode(PadCore *p, int port, int slot, int term, int offs);
/* writes out[32] only when the return value is > 0 */
int pad_read(PadCore *p, int port, int slot, uint8_t out[32]);

#endif
