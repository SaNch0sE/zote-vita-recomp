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
int zoe_robot_arg(int argc, char **argv, int *i);     /* zoe_robot.c */
void zoe_robot_tick(void);
extern volatile uint32_t zoe_files_read;                 /* zoe_jsif.c: bytes the game itself has read so far: the data is in its memory soon, unpacked */
struct R5900Ctx;
void zoe_ran(struct R5900Ctx *c, uint32_t n, uint32_t where);        /* zoe_debris.c: n loop turns of the original at `where`, its time */
void zoe_ref_tick(void) __attribute__((weak));

/* zoe_effects.c: a sprite's packet and the first word of its short form: word 1 is where the corners are, 8-23 the matrix, the rest is as in the packet before */
enum { ZOE_SPRITE = 0x150 };
#define ZOE_SHORT 0x10A50012u
/* A tag of our own: word 2 packets of ZOE_SPRITE bytes each lie at word 1, then the list goes on behind it. Such places are no memory of the game's */
#define ZOE_ELSEWHERE 0x10A60000u
enum { ZOE_EXTRA = 0x0A000000, ZOE_SLOTS = 3 * 900, ZOE_PIECES = 3 * 400, ZOE_EXTRA_SIZE = ZOE_SLOTS * ZOE_SPRITE + ZOE_PIECES * 96 };      /* then the further pieces of what has more than 48 corners */
/* What the reader of the lists has to know of each: mat, the first packet of the pass with the same material (counted as all are), NO_SPRITE: it is something else;
 * cls: zd_be_class() of its alpha; like: with the same corners of the texture and the same cls as the one before; off: not drawn */
typedef struct { uint16_t mat; uint8_t cls, like : 1, off : 1; } ZoeNote;
enum { ZOE_NO_SPRITE = 0xFFFF };
extern ZoeNote zoe_note[ZOE_SLOTS];
extern uint8_t *zoe_extra, *zoe_corners;                 /* and of each, if it is a sprite, a copy of its two corners, 96 bytes; both stay for two passes more */
int zoe_effects_ahead(struct R5900Ctx *c);                      /* zoe_effects.c: before the first list of a pass; 1: there is something to do for the fourth core */
void zoe_effects_mate(void);                             /* and this is it */
extern int zoe_short_sprites;
#endif
