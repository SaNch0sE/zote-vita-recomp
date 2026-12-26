/* svc_audio_out.h - audio output: SPSC ring of 48 kHz stereo s16 frames -> feeder -> sceAudioOut (Vita). */
#ifndef SVC_AUDIO_OUT_H
#define SVC_AUDIO_OUT_H

#include <stdint.h>

#define SVC_AUD_CAP 4096u          /* frames */
#define SVC_AUD_GRAIN 256u         /* frames per sceAudioOutOutput */

typedef struct {
    int16_t buf[SVC_AUD_CAP * 2];
    volatile uint32_t rd, wr;      /* frame counters (wr - rd = level) */
    volatile int muted;
    uint64_t overflow, muted_drop, underrun;
} SvcAudRing;

void svc_aud_ring_init(SvcAudRing *r);
uint32_t svc_aud_ring_level(const SvcAudRing *r);
uint32_t svc_aud_ring_push(SvcAudRing *r, const int16_t *st, uint32_t n);          /* producer; returns accepted */
uint32_t svc_aud_ring_pop(SvcAudRing *r, int16_t *st, uint32_t n);                 /* consumer; fills n, returns taken */
void svc_aud_ring_mute(SvcAudRing *r, int on);
void svc_aud_ring_flush(SvcAudRing *r);

#ifdef __vita__
int svc_audio_out_init(int priority);              /* 0 = ok; opens BGM 48k stereo, starts the feeder */
void svc_audio_out_push(const int16_t *stereo48, uint32_t frames);   /* the engine sink */
void svc_audio_out_set_mute(int on);
uint32_t svc_audio_out_level(void);                /* frames waiting */
void svc_audio_out_flush(void);
void svc_audio_out_stop(void);
#endif

#endif
