/* zoe_load.h - the picture shown while the game starts: a frame, a word and a gauge in the manner of the game's menus.
 * Shapes only, nothing of the game's files. Knows nothing of the Vita: docs/zoe/scripts/loadpic.c draws it on the PC. */
#ifndef ZOE_LOAD_H
#define ZOE_LOAD_H
#include <stdint.h>

/* four corners in turn, x and y in pixels of 960x544, and the colours at the left and the right end (R in the low byte) */
typedef void (*ZoeLoadQuad)(void *u, const float xy[8], uint32_t left, uint32_t right);

#define ZL(r, g, b) (0xFF000000u | (uint32_t)(b) << 16 | (uint32_t)(g) << 8 | (uint32_t)(r))
#define ZL_GREEN ZL(0x14, 0xC7, 0x74)
#define ZL_DARK ZL(0x08, 0x46, 0x29)
#define ZL_FAINT ZL(0x05, 0x26, 0x17)

static inline void zl_box(ZoeLoadQuad q, void *u, float x, float y, float w, float h, uint32_t l, uint32_t r)
{
    q(u, (float[8]){x, y, x + w, y, x + w, y + h, x, y + h}, l, r);
}
static inline void zl_frame(ZoeLoadQuad q, void *u, float x, float y, float w, float h, float t, uint32_t c)
{
    zl_box(q, u, x, y, w, t, c, c); zl_box(q, u, x, y + h - t, w, t, c, c);
    zl_box(q, u, x, y + t, t, h - 2 * t, c, c); zl_box(q, u, x + w - t, y + t, t, h - 2 * t, c, c);
}
static inline float zl_root(float v)
{
    float r = v > 1 ? v : 1;
    for (int i = 0; i < 12; i++) r = (r + v / r) / 2;
    return r;
}
/* a letter: strokes between points of a grid 8 wide and 8 high */
static inline void zl_letter(ZoeLoadQuad q, void *u, const char *s, float x, float y, float w, float h, float t, uint32_t c)
{
    for (; s[0] && s[1]; s += s[2] == ' ' ? 3 : 2) {
        if (!s[2] || s[2] == ' ') continue;                                       /* the end of a line of strokes */
        float ax = x + (float)(s[0] - 'a') * w / 8, ay = y + (float)(s[1] - '0') * h / 8;
        float bx = x + (float)(s[2] - 'a') * w / 8, by = y + (float)(s[3] - '0') * h / 8;
        float dx = bx - ax, dy = by - ay, n = zl_root(dx * dx + dy * dy);
        dx *= t / 2 / n; dy *= t / 2 / n;
        ax -= dx * .8f; ay -= dy * .8f; bx += dx * .8f; by += dy * .8f;           /* so that corners close */
        q(u, (float[8]){ax + dy, ay - dx, bx + dy, by - dx, bx - dy, by + dx, ax - dy, ay + dx}, c, c);
    }
}

/* done: 0 to 1; time in seconds, for what moves */
static inline void zoe_load_picture(ZoeLoadQuad q, void *u, float done, float time)
{
    static const char *const word[7] = {"a0a8i8", "b0h0i1i7h8b8a7a1b0", "a8d0e0i8 b5h5", "a0g0i2i6g8a8a0", "a0a8", "a8a0i8i0", "i1h0b0a1a7b8h8i7i4e4"};
    const float X = 270, Y = 206, W = 420, H = 132;
    done = done < 0 ? 0 : done > 1 ? 1 : done;
    zl_box(q, u, 0, 0, 960, 544, ZL(0, 0, 0), ZL(0, 0, 0));
    /* thin lines through the picture, as behind the menus */
    zl_box(q, u, 0, Y + H + 26, 960, 1, ZL_FAINT, ZL_DARK); zl_box(q, u, 0, Y - 27, 960, 1, ZL_DARK, ZL_FAINT);
    zl_box(q, u, X + 94, 0, 1, 544, ZL_FAINT, ZL_FAINT); zl_box(q, u, X + W - 61, 0, 1, 544, ZL_FAINT, ZL_FAINT);
    zl_frame(q, u, X, Y, W, H, 3, ZL_GREEN);
    zl_box(q, u, X, Y, W / 2, 10, ZL_GREEN, ZL_GREEN); zl_box(q, u, X + W / 2, Y + H - 10, W / 2, 10, ZL_GREEN, ZL_GREEN);
    for (int i = 0; i < 7; i++) zl_letter(q, u, word[i], X + 34 + (float)i * 33 + (i > 4 ? -20 : 0), Y + 34, 22, 18, 3.4f, ZL(0x46, 0xF0, 0x7C));
    /* the gauge */
    const float gx = X + 32, gy = Y + 74, gw = W - 64, gh = 22, in = gw - 16;
    zl_frame(q, u, gx, gy, gw, gh, 2, ZL_GREEN);
    zl_box(q, u, gx, gy, 5, gh, ZL_GREEN, ZL_GREEN); zl_box(q, u, gx + gw - 5, gy, 5, gh, ZL_GREEN, ZL_GREEN);
    zl_box(q, u, gx + 8, gy + 6, in * done, gh - 12, ZL(0x0C, 0x5A, 0x36), ZL_GREEN);
    for (int i = 1; i < 3; i++) zl_box(q, u, gx + 8 + in * (float)i / 3, gy + 4, 2, gh - 8, ZL_GREEN, ZL_GREEN);
    /* a short light line runs below it, so that it can be seen that nothing hangs */
    float run = time * .8f; run -= (float)(int)run;
    zl_box(q, u, gx, gy + gh + 6, gw, 2, ZL_DARK, ZL_DARK);
    zl_box(q, u, gx + (gw - 60) * run, gy + gh + 6, 60, 2, ZL_DARK, ZL(0xC0, 0xFF, 0xE0));
}
#endif
