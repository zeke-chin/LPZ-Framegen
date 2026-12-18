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

/* One reader per game session. The device opens only while CONFIG requests audio. */
int audio_start(pid_t pid);
void audio_stop(void);
const audio_stats *audio_get_stats(void);

#endif
