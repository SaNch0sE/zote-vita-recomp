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
/* A tag of our own: word 2 packets of ZOE_SPRITE bytes each lie at word 1, then the list goes on behind it. Such places are no memory of the game's */
#define ZOE_ELSEWHERE 0x10A60000u
enum { ZOE_EXTRA = 0x0A000000, ZOE_EXTRA_SIZE = 3 * 900 * ZOE_SPRITE };
extern uint8_t *zoe_extra;
int zoe_effects_ahead(struct R5900Ctx *c);                      /* zoe_effects.c: before the first list of a pass; 1: there is something to do for the fourth core */
void zoe_effects_mate(void);                             /* and this is it */
extern int zoe_short_sprites;
#endif
