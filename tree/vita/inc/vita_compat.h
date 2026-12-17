/* vita_compat.h - force-included (-include) into every HLE unit of the Vita build: POSIX bits newlib-vita
 * lacks. timegm: hle_mcfs_host.c (memory-card file times); implemented in hle_vita.c. New file for PS2RC-Vita. */
#ifndef PS2RC_VITA_COMPAT_H
#define PS2RC_VITA_COMPAT_H
#include <time.h>
time_t timegm(struct tm *tm);
#endif
