/* loadpic.c - draws the loading picture (tree/vita/zoe/zoe_load.h) on the PC, as a PPM of 960x544.
 *     cc -O2 -o loadpic docs/zoe/scripts/loadpic.c && ./loadpic 0.6 0.5 > picture.ppm      (part done, seconds) */
#include <stdio.h>
#include <stdlib.h>
#include "../../../tree/vita/zoe/zoe_load.h"
static unsigned char px[544][960][3];
static void quad(void *u, const float *p, uint32_t l, uint32_t r)
{
    float x0 = p[0], x1 = p[0];
    (void)u;
    for (int i = 1; i < 4; i++) { if (p[2 * i] < x0) x0 = p[2 * i]; if (p[2 * i] > x1) x1 = p[2 * i]; }
    for (int y = 0; y < 544; y++) for (int x = 0; x < 960; x++) {
        float cx = (float)x + .5f, cy = (float)y + .5f;
        int pos = 0, neg = 0;
        for (int i = 0; i < 4; i++) {
            const float *a = p + 2 * i, *b = p + 2 * ((i + 1) & 3);
            float s = (b[0] - a[0]) * (cy - a[1]) - (b[1] - a[1]) * (cx - a[0]);
            if (s > 0) pos = 1; else neg = 1;
        }
        if (pos && neg) continue;
        float t = (cx - x0) / (x1 - x0);
        for (int k = 0; k < 3; k++) px[y][x][k] = (unsigned char)((float)(l >> 8 * k & 255) * (1 - t) + (float)(r >> 8 * k & 255) * t);
    }
}
int main(int n, char **a)
{
    zoe_load_picture(quad, NULL, n > 1 ? (float)atof(a[1]) : 0, n > 2 ? (float)atof(a[2]) : 0);
    printf("P6 960 544 255\n");
    return fwrite(px, 1, sizeof px, stdout) != sizeof px;
}
