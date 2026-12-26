/* livearea.c - draws the LiveArea pictures with the shapes of the loading picture (tree/vita/zoe/zoe_load.h): own work,
 * nothing of the game's files. livearea.py builds and runs it and makes the PNGs.
 *     ./livearea icon0|bg|startup|pic0 > picture.ppm */
#include <stdio.h>
#include <string.h>
#include "../../../tree/vita/zoe/zoe_load.h"
#define SS 4                                             /* samples a pixel each way: smooth edges */
static float px[544 * SS][960 * SS][3];
static int W = 960, H = 544;

static void quad(void *u, const float *p, uint32_t l, uint32_t r)
{
    float x0 = p[0], x1 = p[0], y0 = p[1], y1 = p[1];
    (void)u;
    for (int i = 1; i < 4; i++) {
        if (p[2 * i] < x0) x0 = p[2 * i];
        if (p[2 * i] > x1) x1 = p[2 * i];
        if (p[2 * i + 1] < y0) y0 = p[2 * i + 1];
        if (p[2 * i + 1] > y1) y1 = p[2 * i + 1];
    }
    int xa = (int)(x0 * SS) - 1, xb = (int)(x1 * SS) + 1, ya = (int)(y0 * SS) - 1, yb = (int)(y1 * SS) + 1;
    if (xa < 0) xa = 0;
    if (ya < 0) ya = 0;
    if (xb >= W * SS) xb = W * SS - 1;
    if (yb >= H * SS) yb = H * SS - 1;
    for (int y = ya; y <= yb; y++) for (int x = xa; x <= xb; x++) {
        float cx = ((float)x + .5f) / SS, cy = ((float)y + .5f) / SS;
        int pos = 0, neg = 0;
        for (int i = 0; i < 4; i++) {
            const float *a = p + 2 * i, *b = p + 2 * ((i + 1) & 3);
            float s = (b[0] - a[0]) * (cy - a[1]) - (b[1] - a[1]) * (cx - a[0]);
            if (s > 0) pos = 1; else if (s < 0) neg = 1;
        }
        if (pos && neg) continue;
        float t = (cx - x0) / (x1 - x0);
        for (int k = 0; k < 3; k++) px[y][x][k] = (float)(l >> 8 * k & 255) * (1 - t) + (float)(r >> 8 * k & 255) * t;
    }
}

static void word(const char *s, float x, float y, float w, float h, float t, float step, uint32_t c)
{
    static const struct { char c; const char *s; } F[] = {
        {'A', "a8d0e0i8 b5h5"}, {'D', "a0g0i2i6g8a8a0"}, {'E', "i0a0a8i8 a4g4"}, {'F', "i0a0a8 a4g4"}, {'H', "a0a8 i0i8 a4i4"}, {'I', "e0e8"},
        {'N', "a8a0i8i0"}, {'O', "b0h0i1i7h8b8a7a1b0"}, {'R', "a8a0h0i1i3h4a4 e4i8"}, {'S', "i1h0b0a1a3b4h4i5i7h8b8a7"}, {'T', "a0i0 e0e8"},
        {'V', "a0e8i0"}, {'Z', "a0i0a8i8"}};
    for (; *s; s++, x += step)
        for (unsigned i = 0; i < sizeof F / sizeof *F; i++) if (F[i].c == *s) zl_letter(quad, NULL, F[i].s, x, y, w, h, t, c);
}
/* a frame of the menus: thin, with a thick half at the top left and at the bottom right */
static void frame(float x, float y, float w, float h, float t, float thick)
{
    zl_frame(quad, NULL, x, y, w, h, t, ZL_GREEN);
    zl_box(quad, NULL, x, y, w / 2, thick, ZL_GREEN, ZL_GREEN);
    zl_box(quad, NULL, x + w / 2, y + h - thick, w / 2, thick, ZL_GREEN, ZL_GREEN);
}

/* a made-up area map, seen from above at an angle, as the menu shows its maps */
static float ox, oy, sc;
static void at(float *o, float x, float y, float z) { o[0] = ox + (x * .87f - y * .5f) * sc; o[1] = oy + (x * .42f + y * .62f - z * .8f) * sc; }
static void block(float x, float y, float w, float d, float z0, float z1, uint32_t top, uint32_t front, uint32_t side)
{
    float q[8];
    at(q, x, y + d, z0); at(q + 2, x + w, y + d, z0); at(q + 4, x + w, y + d, z1); at(q + 6, x, y + d, z1); quad(NULL, q, front, front);
    at(q, x + w, y, z0); at(q + 2, x + w, y + d, z0); at(q + 4, x + w, y + d, z1); at(q + 6, x + w, y, z1); quad(NULL, q, side, side);
    at(q, x, y, z1); at(q + 2, x + w, y, z1); at(q + 4, x + w, y + d, z1); at(q + 6, x, y + d, z1); quad(NULL, q, top, top);
}
static void map(float cx, float cy, float scale, float dim)
{
    #define C(r, g, b) ZL((int)((r) * dim), (int)((g) * dim), (int)((b) * dim))
    uint32_t ground = C(6, 92, 52), low = C(5, 62, 36), top = C(48, 190, 124), front = C(18, 128, 78), side = C(10, 100, 60), big = C(70, 220, 148);
    ox = cx; oy = cy; sc = scale;
    block(-5, -5, 10, 10, -.35f, 0, ground, low, low);
    block(-4.6f, -.35f, 9.2f, .3f, 0, .01f, low, low, low); block(1.7f, -4.6f, .3f, 9.2f, 0, .01f, low, low, low);
    static const float B[][5] = {{-4.4f, -4.4f, 1, 1.4f, .7f}, {-3, -4.4f, 1, .8f, .4f}, {-1.6f, -4.4f, 1.2f, 1, .9f}, {0, -4.3f, 1.2f, .7f, .5f}, {2.5f, -4.4f, 1.8f, .8f, .6f},
        {2.5f, -3.2f, .8f, 1, .4f}, {3.7f, -3.2f, .8f, 1, .4f}, {-4.4f, -2.4f, .8f, 1.6f, .5f}, {2.6f, -1.7f, 1.8f, .9f, .9f}, {-4.4f, .4f, .8f, .8f, .5f}, {-4.4f, 1.6f, .8f, .8f, .5f},
        {2.4f, .4f, .9f, 1.7f, .5f}, {3.7f, .4f, .9f, 1.7f, .5f}, {-4.4f, 3, 1.6f, 1.4f, .7f}, {-2.2f, 3.3f, .6f, 1, .4f}, {-1.2f, 3.3f, .6f, 1, .4f}, {-.2f, 3.3f, 1.4f, 1, .6f}, {2.6f, 2.9f, 1.8f, 1.4f, 1}};
    for (unsigned i = 0; i < 9; i++) block(B[i][0], B[i][1], B[i][2], B[i][3], 0, B[i][4], top, front, side);
    block(-3, -2.8f, 4.2f, 2.1f, 0, .5f, top, front, side); block(-3, -2.8f, 4.2f, 5.5f, 0, .5f, top, front, side);
    block(-2.4f, -2.2f, 3, 4.3f, .5f, 1.2f, big, front, side);
    for (unsigned i = 9; i < sizeof B / sizeof *B; i++) block(B[i][0], B[i][1], B[i][2], B[i][3], 0, B[i][4], top, front, side);
}

int main(int n, char **a)
{
    const char *s = n > 1 ? a[1] : "";
    const uint32_t LIGHT = ZL(0x46, 0xF0, 0x7C), GREY = ZL(0xB4, 0xC4, 0xBC);
    if (!strcmp(s, "pic0")) zoe_load_picture(quad, NULL, 0, 0);                    /* the loading picture as it begins: no cut between the two */
    else if (!strcmp(s, "icon0")) {
        W = H = 128;
        map(64, 72, 10.5f, .42f);
        zl_box(quad, NULL, 0, 44, 128, 40, ZL(0, 0, 0), ZL(0, 0, 0));
        zl_box(quad, NULL, 0, 41, 64, 4, ZL_GREEN, ZL_GREEN); zl_box(quad, NULL, 64, 43, 64, 2, ZL_GREEN, ZL_GREEN);
        zl_box(quad, NULL, 0, 83, 64, 2, ZL_GREEN, ZL_GREEN); zl_box(quad, NULL, 64, 83, 64, 4, ZL_GREEN, ZL_GREEN);
        word("ZOE", 17, 53, 26, 22, 5, 34, LIGHT);
    } else if (!strcmp(s, "startup")) {
        W = 280; H = 158;
        zl_box(quad, NULL, 0, 78, 280, 1, ZL_FAINT, ZL_DARK); zl_box(quad, NULL, 62, 0, 1, 158, ZL_FAINT, ZL_FAINT); zl_box(quad, NULL, 217, 0, 1, 158, ZL_FAINT, ZL_FAINT);
        zl_box(quad, NULL, 0, 38, 280, 58, ZL(0, 0, 0), ZL(0, 0, 0));                /* the Vita writes its own "Start" below this */
        zl_box(quad, NULL, 0, 35, 140, 6, ZL_GREEN, ZL_GREEN); zl_box(quad, NULL, 140, 38, 140, 3, ZL_GREEN, ZL_GREEN);
        zl_box(quad, NULL, 0, 93, 140, 3, ZL_GREEN, ZL_GREEN); zl_box(quad, NULL, 140, 93, 140, 6, ZL_GREEN, ZL_GREEN);
        word("ZOE", 71, 53, 38, 28, 6, 50, LIGHT);
    } else if (!strcmp(s, "bg")) {
        W = 840; H = 500;
        /* the Vita puts its round buttons over x 270-570, y 0-63, the page's corner over 765-840, 0-70, the gate over 275-565, 134-302 */
        zl_box(quad, NULL, 0, 60, 840, 1, ZL_FAINT, ZL_DARK); zl_box(quad, NULL, 0, 402, 840, 1, ZL_DARK, ZL_FAINT);
        zl_box(quad, NULL, 120, 0, 1, 500, ZL_FAINT, ZL_FAINT); zl_box(quad, NULL, 720, 0, 1, 500, ZL_FAINT, ZL_FAINT);
        map(420, 232, 44, .5f);
        zl_box(quad, NULL, 0, 0, 840, 78, ZL(0, 0, 0), ZL(0, 0, 0)); zl_box(quad, NULL, 0, 386, 840, 114, ZL(0, 0, 0), ZL(0, 0, 0));
        zl_box(quad, NULL, 0, 402, 840, 1, ZL_DARK, ZL_FAINT); zl_box(quad, NULL, 120, 386, 1, 114, ZL_FAINT, ZL_FAINT); zl_box(quad, NULL, 720, 386, 1, 114, ZL_FAINT, ZL_FAINT);
        frame(40, 78, 760, 308, 3, 10);
        word("ZONE OF THE ENDERS", 42, 416, 30, 28, 4.4f, 42.7f, LIGHT);
        word("VITA", 42, 466, 13, 12, 2, 19, GREY);
        /* a gauge at the bottom right, as beside the menus */
        zl_box(quad, NULL, 480, 472, 120, 1, ZL_FAINT, ZL_GREEN);
        zl_frame(quad, NULL, 600, 464, 200, 16, 2, ZL_GREEN); zl_box(quad, NULL, 606, 469, 150, 6, ZL(0x0C, 0x5A, 0x36), ZL_GREEN);
        zl_box(quad, NULL, 600, 464, 4, 16, ZL_GREEN, ZL_GREEN); zl_box(quad, NULL, 796, 464, 4, 16, ZL_GREEN, ZL_GREEN);
    } else return fprintf(stderr, "livearea icon0|bg|startup|pic0\n"), 2;
    printf("P6 %d %d 255\n", W, H);
    for (int y = 0; y < H; y++) for (int x = 0; x < W; x++) for (int k = 0; k < 3; k++) {
        float v = 0;
        for (int j = 0; j < SS * SS; j++) v += px[y * SS + j / SS][x * SS + j % SS][k];
        putchar((int)(v / (SS * SS) + .5f));
    }
    return 0;
}
