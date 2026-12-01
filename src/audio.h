#ifndef MD64_AUDIO_H
#define MD64_AUDIO_H
#include "types.h"
#define WAVE_N 512
#define SPEC_N 256
enum { DRIVE_SILENT = 0, DRIVE_REAL = 1, DRIVE_PRETEND = 2 };
typedef struct {
    float bass, mid, treb, bass_att, mid_att, treb_att, vol;
    float wave[2][WAVE_N];     /* -1..1 */
    float spec[2][SPEC_N];     /* 0..~1 */
    int beat;                  /* 1 on frames with a strong beat */
    float bpm;
} AudioFrame;
extern AudioFrame g_audio;
void audio_init(u32 seed);
/* drive: DRIVE_*; level 0..1 and onset only used in DRIVE_REAL; onset 1 = a new sound, 2 = one found
   already playing when the VRU started listening (its timing unknown) */
void audio_update(float dt, int drive, float level, int onset);
void audio_set_sensitivity(float g);
void audio_set_inference(int on);      /* 1 (default): synthesise the low end from VRU timing; 0: before Nov 23 */
int  audio_inference(void);
float audio_density(void);
float audio_energy(void);            /* overall gate 0..1 (harness, Song Lab) */             /* 0..1: how continuously the VRU heard sound over ~6 s */
int  audio_section(void);
u32  audio_kicks(void);
void audio_set_onset_lag(float s);    /* how late the VRU reports a new sound (s); default 0.15 */
float audio_onset_lag(void);                /* synthetic kicks played (energy > 0.3) */              /* groove pattern: 0 sparse, 1 groove, 2 full, 3 breakdown */   /* 1..8, default 4: how strongly the visuals follow the VRU */
#endif
