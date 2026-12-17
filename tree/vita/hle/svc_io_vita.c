/* svc_io_vita.c - Vita backend of svc_io.h over sceIo (public vitasdk only). Compile/link-checked on host;
 * device behaviour (rename/sync semantics, stat time zone) is not yet measured on the device.
 * Times: now() = local RTC (as the PSP layer); file times are the raw SceIoStat st_mtime fields, read and written
 * without zone conversion (open: whether sceIo stores UTC or local time). */
#include <string.h>
#include <psp2/io/fcntl.h>
#include <psp2/io/stat.h>
#include <psp2/io/dirent.h>
#include <psp2/rtc.h>
#include "svc_io.h"

static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= m <= 2;
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

static int64_t dt_secs(const SceDateTime *t)
{
    if (!t->year) return SVC_IO_BASE_TIME;
    return days_from_civil(t->year, t->month, t->day) * 86400 + t->hour * 3600 + t->minute * 60 + t->second;
}

static void secs_dt(int64_t s, SceDateTime *o)
{
    int64_t days = s >= 0 ? s / 86400 : -((-s + 86399) / 86400);
    int64_t sod = s - days * 86400;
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
    memset(o, 0, sizeof *o);
    o->year = (unsigned short)y;
    o->month = (unsigned short)m;
    o->day = (unsigned short)d;
    o->hour = (unsigned short)(sod / 3600);
    o->minute = (unsigned short)(sod / 60 % 60);
    o->second = (unsigned short)(sod % 60);
}

int64_t svc_io_now(void)
{
    SceDateTime t;
    if (sceRtcGetCurrentClockLocalTime(&t) < 0) return SVC_IO_BASE_TIME;
    return dt_secs(&t);
}

const char *svc_io_default_root(void) { return 0; }
int svc_io_dirs_base_time(void) { return 0; }

int svc_io_exists(const char *path)
{
    SceIoStat st;
    if (sceIoGetstat(path, &st) < 0) return 0;
    return SCE_S_ISDIR(st.st_mode) ? 2 : 1;
}

int svc_io_list(const char *dir, SvcIoListFn fn, void *ctx)
{
    SceUID d = sceIoDopen(dir);
    if (d < 0) return -1;
    static SceIoDirent e;
    while (sceIoDread(d, &e) > 0) {
        if (!strcmp(e.d_name, ".") || !strcmp(e.d_name, "..")) continue;
        int is_dir = SCE_S_ISDIR(e.d_stat.st_mode);
        fn(ctx, e.d_name, is_dir, is_dir ? 0u : (uint32_t)e.d_stat.st_size, dt_secs(&e.d_stat.st_mtime));
    }
    sceIoDclose(d);
    return 0;
}

int svc_io_mkdir(const char *p) { return sceIoMkdir(p, 0777) < 0 ? -1 : 0; }
int svc_io_rmdir(const char *p) { return sceIoRmdir(p) < 0 ? -1 : 0; }
int svc_io_remove(const char *p) { return sceIoRemove(p) < 0 ? -1 : 0; }
int svc_io_rename_raw(const char *from, const char *to) { return sceIoRename(from, to) < 0 ? -1 : 0; }

int64_t svc_io_pread(const char *path, uint32_t off, void *dst, uint32_t n)
{
    SceUID fd = sceIoOpen(path, SCE_O_RDONLY, 0);
    if (fd < 0) return -1;
    int r = n ? sceIoPread(fd, dst, n, (SceOff)off) : 0;
    sceIoClose(fd);
    return r < 0 ? -1 : (int64_t)r;
}

int64_t svc_io_pwrite(const char *path, uint32_t off, const void *src, uint32_t n, int create)
{
    SceUID fd = sceIoOpen(path, create ? (SCE_O_WRONLY | SCE_O_CREAT | SCE_O_TRUNC) : SCE_O_WRONLY, 0777);
    if (fd < 0) return -1;
    int64_t r = 0;
    if (n) {
        int w = sceIoPwrite(fd, src, n, (SceOff)off);
        r = w == (int)n ? (int64_t)n : -1;
    }
    if (sceIoClose(fd) < 0) r = -1;
    return r;
}

void svc_io_set_mtime(const char *path, int64_t t)
{
    SceIoStat st;
    memset(&st, 0, sizeof st);
    secs_dt(t, &st.st_mtime);
    sceIoChstat(path, &st, SCE_CST_MT);
}
