/* zoe_debug.c - development aids: the engine's object lists in the end-of-run report, the game's own debug print.
 *
 * Every object of the game (KCEJ's "actor") sits in one of 9 priority lists; the frame function (zoeFrame) calls the
 * update method of each, list by list. List head: 12 bytes, +0 pause mask, +4 first actor. Actor: +3 state (1 = to be
 * deleted), +8 next, +12 method table (+16 this-offset and +20 address of the update method). */
#include <string.h>
#include "hle.h"
#include "zoe.h"

void zoe_actor_report(void)
{
    uint32_t lists = HLE_SYM_actor_lists;
    for (int level = 0; level < 9; level++) {
        LOG("actors, level %d (pause mask %02x):", level, gb(lists + 12 * level));
        int n = 0;
        for (uint32_t a = gw(lists + 12 * level + 4); a && n < 200; a = gw(a + 8), n++)
            LOG(" %08x:%08x%s", a, gw(gw(a + 12) + 20), gb(a + 3) == 1 ? "x" : "");
        LOG("%s\n", n ? "" : " none");
    }
}

/* The game's debug print, empty in the released program: printf(format, up to 7 integer arguments). -v 1 shows it. */
HLE_FN(zoeDebugPrint)
{
    if (hle_verbose < 1) return;
    char out[512], spec[16];
    const char *f = gstr(ARG(0));
    size_t n = 0;
    int arg = 1;
    while (*f && n < sizeof out - 1) {
        if (*f != '%') { out[n++] = *f++; continue; }
        size_t k = strspn(f + 1, "-+ #0123456789.lh") + 2;   /* up to and with the conversion letter */
        char conv = f[k - 1];
        if (k >= sizeof spec || !conv) break;
        size_t s = 0;
        for (size_t i = 0; i < k; i++) if (f[i] != 'l' && f[i] != 'h') spec[s++] = f[i];
        spec[s] = 0;
        f += k;
        uint32_t v = conv != '%' && arg < 8 ? ARG(arg++) : 0;
        if (conv == '%') out[n++] = '%';
        else if (conv == 's') n += (size_t)snprintf(out + n, sizeof out - n, spec, v ? gstr(v) : "(null)");
        else if (strchr("dixXucop", conv)) { if (conv == 'p') spec[s - 1] = 'x'; n += (size_t)snprintf(out + n, sizeof out - n, spec, v); }
        else n += (size_t)snprintf(out + n, sizeof out - n, "<%s>", spec);   /* floating point: not decoded */
        if (n > sizeof out - 1) n = sizeof out - 1;
    }
    out[n] = 0;
    LOG("GAME: %s%s", out, n && out[n - 1] == '\n' ? "" : "\n");
}
