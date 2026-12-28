/* zoe_start.c - what a player's start needs: the settings when there is no args.txt, and a look at the data folder before
 * anything is loaded, with words on the screen instead of a program that ends without one. */
#include <stdio.h>
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/kernel/processmgr.h>
#include "hle.h"
#include "gxv_shaders.h"
#include "zoe_start.h"

/* args.txt adds to these; one that names --elf itself replaces them all (tests) */
const char *const bare_play_args[] = {
    "--elf", VITA_ROOT "disc/SLES_501.11", "--disc", VITA_ROOT "disc", "--discmap", VITA_ROOT "discmap.txt",
    "--log", VITA_ROOT "log.txt", "--memcard", VITA_ROOT "mc", "--movies", VITA_ROOT "movies",
    "--max-seconds", "1000000000", "--draw", "1", "--snd", "1", "--date", "1", "--wide", "1", NULL
};

void zoe_cannot_start(const char *what, const char *how)
{
    const char *const lines[] = {what, "", how, "", "HOW TO MAKE AND COPY THE GAME'S FILES:", "GITHUB.COM/SANCH0SE/ZOTE-VITA-RECOMP"};
    gxv_text_screen("ZONE OF THE ENDERS CANNOT START", lines, sizeof lines / sizeof lines[0], 0);
    sceKernelExitProcess(4);
}

/* ZOE.DAT as tools/cut.py leaves it: its first 24 bytes say how long it has to be (src/zoe_cut.c) */
static int cut_and_complete(const char *path, long long bytes, long long whole)
{
    uint32_t v[6] = {0};
    SceUID f = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (f < 0) return 0;
    int n = sceIoRead(f, v, sizeof v);
    sceIoClose(f);
    return n == (int)sizeof v && !memcmp(v, "ZOECUT1", 8) && v[2] == whole && (long long)v[3] + v[4] == bytes;
}

void bare_look_at_data(void)
{
    static const struct { const char *name; long long bytes; } NEED[] = {        /* PAL, SLES-50111 1.00 */
        {"disc/SLES_501.11", 3013592}, {"disc/ZOE.DAT", 1917693952}, {"disc/SYSTEM.CNF", 0},
        {"disc/MODULES/IOP_MAIN.IRX", 0}, {"discmap.txt", 0}, {"iso_meta.bin", 0},
    };
    char path[128], what[96];
    for (unsigned i = 0; i < sizeof NEED / sizeof NEED[0]; i++) {
        SceIoStat st;
        snprintf(path, sizeof path, VITA_ROOT "%s", NEED[i].name);
        int r = sceIoGetstat(path, &st);
        if (r >= 0 && st.st_size > 0 && (!NEED[i].bytes || st.st_size == NEED[i].bytes || cut_and_complete(path, st.st_size, NEED[i].bytes))) continue;
        snprintf(what, sizeof what, "%s: %s", r < 0 ? "FILE MISSING" : "FILE NOT COMPLETE", NEED[i].name);
        zoe_cannot_start(what, r < 0 ? "COPY THE FOLDER ZOE-VITA TO UX0:DATA/" : "COPY IT TO UX0:DATA/ZOE-VITA/ AGAIN");
    }
}
