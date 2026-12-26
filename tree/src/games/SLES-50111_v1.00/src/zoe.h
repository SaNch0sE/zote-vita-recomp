/* zoe.h - shared by this pack's modules */
#ifndef ZOE_H
#define ZOE_H
void zoe_actor_report(void);
int zoe_ref_arg(int argc, char **argv, int *i) __attribute__((weak));   /* PC: host/zoe_ref.c */
int zoe_wide_arg(int argc, char **argv, int *i);      /* zoe_wide.c */
int zoe_stage_arg(int argc, char **argv, int *i);     /* zoe_stage.c */
void zoe_ref_tick(void) __attribute__((weak));
#endif
