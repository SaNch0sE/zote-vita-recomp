/* zoe_sound.h - the game's sound: Konami's driver on the IOP runtime and the SPU2 model, one 5 ms step at a time */
#ifndef ZOE_SOUND_H
#define ZOE_SOUND_H
#include <stdint.h>

#define ZOE_SND_FRAMES 240u                              /* one step: 5 ms at 48 kHz */

void zoe_snd_send(uint32_t fno, uint32_t data);          /* the game's thread: a command for the driver */
void zoe_snd_step(int16_t *out);                         /* always the same thread; stereo, or NULL: nothing is mixed */
int zoe_snd_arg(int argc, char **argv, int *i);
void zoe_snd_report(void);

/* A platform with real sound output (vita/zoe/zoe_snd_vita.c) starts its thread here and returns 1: that thread then
 * calls zoe_snd_step in real time, and another one zoe_snd_load, which waits for nothing and returns 0 without work.
 * Without it, or with --snd 0, the steps follow the game's own time: such runs repeat exactly. */
int zoe_snd_platform_start(void) __attribute__((weak));
void zoe_snd_platform_load(void) __attribute__((weak));
int zoe_snd_loading(void);                               /* a read is waiting to be done */
int zoe_snd_load(void);
void zoe_snd_platform_report(void) __attribute__((weak));
void zoe_disc_load(void);                                /* zoe_jsif.c: reads what the game asked for */
int zoe_snd_start_platform(void);                        /* 1 = real time */
extern volatile int zoe_snd_real_time;

#endif
