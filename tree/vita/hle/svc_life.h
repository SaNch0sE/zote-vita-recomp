/* svc_life.h - lifecycle glue: host sources -> life_core events -> module policies. */
#ifndef SVC_LIFE_H
#define SVC_LIFE_H

#include <stdint.h>
#include "life_core.h"

enum { SVC_SRC_CTRL, SVC_SRC_APPMGR, SVC_SRC_POWER };

/* maps one source value to up to 2 life events (LIFE_EV_*), in order; *prev_intercepted tracks the ctrl edge */
int svc_life_map(int src, uint32_t value, int *prev_intercepted, int ev_out[2]);

#ifdef __vita__
void svc_life_init(void);
void svc_life_poll(void);                    /* once per guest frame: AppMgr events, power flags, ctrl INTERCEPTED */
int svc_life_mc_allowed(void);
int svc_life_quit_requested(void);
#endif

#endif
