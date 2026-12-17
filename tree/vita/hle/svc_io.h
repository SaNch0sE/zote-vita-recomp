/* svc_io.h - the small file backend under svc_mcfs.c (hle_plat_mc_* of hle_memcard.h).
 * Backends: svc_io_win.c (host, deterministic clock, fault/kill injection for host tests) and svc_io_vita.c (sceIo).
 * Paths are absolute, '/'-separated. Times are seconds since 1970-01-01 in the backend's time zone (host: UTC,
 * Vita: local RTC time, as the PSP layer). All functions: 0 / >= 0 = ok, < 0 = error. */
#ifndef SVC_IO_H
#define SVC_IO_H

#include <stdint.h>

typedef void (*SvcIoListFn)(void *ctx, const char *name, int is_dir, uint32_t size, int64_t mtime);

int svc_io_exists(const char *path);                        /* 1 file, 2 directory, 0 none */
int svc_io_list(const char *dir, SvcIoListFn fn, void *ctx);
int svc_io_mkdir(const char *path);
int svc_io_rmdir(const char *path);
int svc_io_remove(const char *path);
int svc_io_rename_raw(const char *from, const char *to);    /* the target is known not to exist */
int64_t svc_io_pread(const char *path, uint32_t off, void *dst, uint32_t n);
int64_t svc_io_pwrite(const char *path, uint32_t off, const void *src, uint32_t n, int create);
void svc_io_set_mtime(const char *path, int64_t t);
int64_t svc_io_now(void);                                   /* the clock that stamps entries */
int svc_io_dirs_base_time(void);                            /* 1: list directories with the base time (host) */
const char *svc_io_default_root(void);                      /* card root when svc_mcfs_root is not set (or NULL) */

#define SVC_IO_BASE_TIME 1130328000LL                       /* 2005-10-26 12:00:00 */

#endif
