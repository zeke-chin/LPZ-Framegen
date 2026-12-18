/* audio.h - the system's Remote Play mix (libSceAvcap2, third_party/hearbridge) sent as G6SP AUDIO, s16 stereo
 * 48 kHz. The game process is not touched. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_AUDIO_H
#define G6_AUDIO_H

#include <stdint.h>
#include <sys/types.h>

typedef struct {
    int open;                 /* capture running */
    int auth_mode;            /* HearBridge auth mode that worked, -1 none */
    int format;               /* 1 s16, 0 f32, -1 not detected yet */
    char stage[96];           /* where opening failed */
    uint64_t reads, frames, sent_frames, empty, overruns, errors, restarts;
} audio_stats;

/* audio_init opens the device once, in main() before any other thread. One reader per game session then sends
 * only while CONFIG requests audio. */
int audio_init(void);
int audio_start(pid_t pid);
void audio_stop(void);
void audio_close(void);   /* release the device before exiting: Stop, Close, Terminate */
const audio_stats *audio_get_stats(void);

#endif
