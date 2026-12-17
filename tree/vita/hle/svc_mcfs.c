/* svc_mcfs.c - hle_plat_mc_* (hle_memcard.h) over svc_io.h. Platform-independent; semantics as the host card model:
 * rename refuses an existing target, every successful write stamps mtime = now(),
 * directories listed with the base time when the backend asks for it, no cached fd (release is a no-op). */
#include <stdio.h>
#include <string.h>
#include "hle_memcard.h"
#include "svc_io.h"

#ifndef SVC_MUTANT
#define SVC_MUTANT 0
#endif

const char *svc_mcfs_root;                     /* card folder or NULL (no card) */
#ifndef HLE_PSP
const char *hle_mc_host_dir;                   /* declared by hle_memcard.h; unused */
#endif

/* ------------------------------------------------------------------ time (proleptic Gregorian, no zone) */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static void to_mc(int64_t t, HleMcTime *o)
{
    int64_t days = t >= 0 ? t / 86400 : -((-t + 86399) / 86400);
    int64_t sod = t - days * 86400;
    int64_t z = days + 719468;
    int64_t era = (z >= 0 ? z : z - 146096) / 146097;
    unsigned doe = (unsigned)(z - era * 146097);
    unsigned yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    int64_t y = (int64_t)yoe + era * 400;
    unsigned doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    unsigned mp = (5 * doy + 2) / 153;
    unsigned d = doy - (153 * mp + 2) / 5 + 1;
    unsigned m = mp < 10 ? mp + 3 : mp - 9;
    y += m <= 2;
    o->sec = (uint8_t)(sod % 60);
    o->min = (uint8_t)(sod / 60 % 60);
    o->hour = (uint8_t)(sod / 3600);
    o->day = (uint8_t)d;
    o->month = (uint8_t)m;
    o->year = (uint16_t)y;
}

static int64_t from_mc(const HleMcTime *t)
{
    return days_from_civil(t->year, t->month, t->day) * 86400 + t->hour * 3600 + t->min * 60 + t->sec;
}

/* ------------------------------------------------------------------ hle_plat_mc_* */
int hle_plat_mc_config(char *root, size_t n)
{
    const char *r = svc_mcfs_root ? svc_mcfs_root : svc_io_default_root();
    if (!r || !r[0]) return 0;
    size_t l = strlen(r);
    snprintf(root, n, "%s%s", r, r[l - 1] == '/' ? "" : "/");
    return 1;
}

void hle_plat_mc_now(HleMcTime *t) { to_mc(svc_io_now(), t); }

void hle_plat_mc_set_mtime(const char *path, const HleMcTime *t) { svc_io_set_mtime(path, from_mc(t)); }

typedef struct { HleMcListFn fn; void *ctx; } ListCtx;

static void list_tr(void *c, const char *name, int is_dir, uint32_t size, int64_t mtime)
{
    ListCtx *lc = (ListCtx *)c;
    HleMcTime mt;
    to_mc(is_dir && svc_io_dirs_base_time() ? SVC_IO_BASE_TIME : mtime, &mt);
    lc->fn(lc->ctx, name, is_dir, is_dir ? 0 : size, &mt, &mt);
}

int hle_plat_mc_list(const char *dir, HleMcListFn fn, void *ctx)
{
    ListCtx lc = {fn, ctx};
    return svc_io_list(dir, list_tr, &lc);
}

int hle_plat_mc_exists(const char *path) { return svc_io_exists(path); }
int hle_plat_mc_mkdir(const char *path) { return svc_io_mkdir(path); }
int hle_plat_mc_rmdir(const char *path) { return svc_io_rmdir(path); }
int hle_plat_mc_remove(const char *path) { return svc_io_remove(path); }

int hle_plat_mc_rename(const char *from, const char *to)
{
#if SVC_MUTANT == 1
    if (svc_io_exists(to)) svc_io_remove(to);  /* negative control: overwrite */
#else
    if (svc_io_exists(to)) return -1;          /* the target must not exist (as the PSP's FAT) */
#endif
    return svc_io_rename_raw(from, to);
}

int64_t hle_plat_mc_read(const char *path, uint32_t off, void *dst, uint32_t n) { return svc_io_pread(path, off, dst, n); }

int64_t hle_plat_mc_write(const char *path, uint32_t off, const void *src, uint32_t n, int create)
{
    int64_t r = svc_io_pwrite(path, off, src, n, create);
#if SVC_MUTANT != 2
    if (r >= 0) svc_io_set_mtime(path, svc_io_now());   /* stamp mtime on every write */
#endif
    return r;
}

void hle_plat_mc_release(void) {}
