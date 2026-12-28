/* zoe_robot.c - plays by itself, for tests of every place of the game (docs/zoe/scripts/tour.py).
 *
 * --robot 1: skips scenes, closes the pause menu, answers "Save?" with no, and otherwise flies about and attacks what is near. Its energy never falls,
 * so there is no GAME OVER. --robot 2: the same, but it watches the scenes. What it does depends on the pass and the game's memory only: two runs on the PC are the same.
 * --robot 3: only flies there and back, and turns to whoever is near. --robot 4: the same, and opens the pause menu at pass 5850 and stays in it.
 * --robot 5: as 3 until pass 4600, then it goes down among the houses and fires at everybody in the crowd all the time.
 * PLACE lines in the log say where the game is from which pass on, for the times of --timing or --each. */
#include <stdlib.h>
#include <string.h>
#include "hle.h"
#include "zoe.h"

enum { SCENE = 0x0048F870, PLAYER = 0x0048F814, ENERGY = 3244, STAGE = 0x0048FCE0, MENU = 0x0049C01C, OVER = 0x0049C884 };
/* byte: a scene runs; the player's object, in it a float (0x48F884 is only a copy of it); name; words: pause menu open, GAME OVER */
enum { START = 0x0008, DOWN = 0x0040, L1 = 0x0400, R1 = 0x0800, TRIANGLE = 0x1000, CIRCLE = 0x2000, CROSS = 0x4000, SQUARE = 0x8000 };
enum { PAUSED = 5850, ENOUGH = 4600 };
static int on;
extern volatile int vita_hurry __attribute__((weak));     /* the Vita's: not held to the clock */

int zoe_robot_arg(int argc, char **argv, int *i)
{
    if (strcmp(argv[*i], "--robot") || *i + 1 >= argc) return 0;
    on = atoi(argv[++*i]);
    return 1;
}

void zoe_robot_tick(void)                                /* once a pass */
{
    static char was[16];
    static const char *what_was;
    static uint32_t full;                                /* the most energy seen in this stage; the bits of positive floats are in their order */
    if (!on) return;
    char name[16];
    gcopy_in(name, STAGE, 8);
    name[8] = 0;
    const char *what = gb(SCENE) ? "scene" : gw(OVER) ? "over" : gw(MENU) ? "menu" : "play";
    if (strcmp(name, was)) full = 0;
    if (what != what_was || strcmp(name, was)) LOG("PLACE %llu %s %s\n", (unsigned long long)hle_mainloop_iters, *name ? name : "-", what);
    strcpy(was, name);
    if (&vita_hurry) {                                   /* the title costs a test 39 s otherwise */
        static int hurried;
        int title = !*name || !strcmp(name, "title") || !strcmp(name, "init");
        if (title != hurried) vita_hurry = title;
        hurried = title;
    }
    what_was = what;
    uint32_t me = gw(PLAYER), e = me ? gw(me + ENERGY) : 0;
    if (!me || gw(OVER)) return;
    if (e > full && e < 0x47000000u) full = e;
    else if (e < full) sw_(me + ENERGY, full);
}

uint16_t hle_dev_pad(uint8_t sticks[4])
{
    if (!on) return 0;
    unsigned p = (unsigned)hle_mainloop_iters, t = p % 100;
    static const uint8_t WAY[6][2] = {{0x80, 0x00}, {0xFF, 0x40}, {0x80, 0x00}, {0x00, 0x40}, {0xC0, 0x00}, {0x80, 0xFF}};
    int title = !strncmp((const char *)hle_ram + STAGE, "init", 4) || !strncmp((const char *)hle_ram + STAGE, "title", 5) || !hle_ram[STAGE];
    if (title || (gb(SCENE) && on != 2)) return t % 50 < 8 ? START : 0;
    if (gb(SCENE)) return 0;
    if (on == 4 && (gw(MENU) || p >= PAUSED)) return p >= PAUSED && p < PAUSED + 8 ? START : 0;
    if (gw(MENU)) return t % 50 < 8 ? TRIANGLE : 0;
    if (gw(OVER)) return t < 8 ? CIRCLE : 0;                 /* CONTINUE */
    if (on == 5 && p >= ENOUGH) {                            /* down (CROSS) half of the time, near and far shots, dashes with shots, a grenade or what the second weapon is */
        const unsigned q = p % 300;
        sticks[2] = WAY[p / 150 % 6][0]; sticks[3] = WAY[p / 150 % 6][1];
        return (t % 12 < 5 ? SQUARE : 0) | (q < 90 ? CROSS : 0) | (q >= 120 && q < 180 ? R1 : 0) | (q >= 200 && q < 206 ? CIRCLE : 0) | (q >= 240 && q < 246 ? L1 : 0);
    }
    if (on >= 3) {                                           /* there and back: 8 s each way, and a turn to whoever is there */
        sticks[2] = p % 800 < 400 ? 0x80 : p % 800 < 600 ? 0xFF : 0x00;
        sticks[3] = p % 1600 < 800 ? 0x00 : 0xFF;
        return t >= 50 && t < 80 ? R1 : 0;
    }
    p %= 600;
    int globe = !strncmp((const char *)hle_ram + STAGE, "gl1", 3);                               /* there CIRCLE goes to another place */
    if (p < 60) return p >= 20 && p < 26 ? DOWN : p >= 40 && p < 46 && !globe ? CIRCLE : 0;      /* the question; in a fight another weapon, and it is used */
    sticks[2] = WAY[p / 100][0];
    sticks[3] = WAY[p / 100][1];
    return (t % 20 < 6 ? SQUARE : 0) | (t >= 50 && t < 80 ? R1 : 0) | (p >= 300 && p < 306 ? L1 : 0) | (p >= 400 && p < 430 ? TRIANGLE : p >= 500 && p < 530 ? CROSS : 0);
}
