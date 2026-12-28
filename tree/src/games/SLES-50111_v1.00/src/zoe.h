/* zoe.h - shared by this pack's modules */
#ifndef ZOE_H
#define ZOE_H
#include <stdint.h>
void zoe_actor_report(void);
int zoe_ref_arg(int argc, char **argv, int *i) __attribute__((weak));   /* PC: host/zoe_ref.c */
int zoe_parts_arg(int argc, char **argv, int *i);     /* zoe_parts.c */
int zoe_pace_arg(int argc, char **argv, int *i);      /* zoe_pace.c */
unsigned zoe_pace_told(void);                         /* passes told they are late, so far */
int zoe_wide_arg(int argc, char **argv, int *i);      /* zoe_wide.c */
int zoe_stage_arg(int argc, char **argv, int *i);     /* zoe_stage.c */
struct R5900Ctx;
void zoe_ran(struct R5900Ctx *c, uint32_t n, uint32_t where);        /* zoe_debris.c: n loop turns of the original at `where`, its time */
void zoe_ref_tick(void) __attribute__((weak));

/* zoe_effects.c: a sprite's packet and the first word of its short form: word 1 is where the corners are, 8-23 the matrix, the rest is as in the packet before */
enum { ZOE_SPRITE = 0x150 };
#define ZOE_SHORT 0x10A50012u
extern int zoe_short_sprites;
#endif
