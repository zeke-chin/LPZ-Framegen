/* waves.h - RAGE wave slots (stream id, position) into a G6SP WAVES message. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_WAVES_H
#define G6_WAVES_H

#include <stdint.h>
#include "g6sp.h"

#define WAVES_MAX 96

typedef struct {
    g6_waves_hdr h;
    g6_wave w[WAVES_MAX];
} waves_msg;

typedef struct {
    uint32_t passes, layout_failures, active, assigned, adat, keys, timed, changed, unsupported, dropped;
} waves_stats;

/* checks the wave pool header (capacity 1280, stride 0x2F0) and the bank pool pointer; 0 = ready */
int waves_init(void);
/* one pass at now_us; returns the message size in bytes (header only when nothing is playing) */
uint32_t waves_read(waves_msg *m, uint64_t now_us);
const waves_stats *waves_get_stats(void);

#endif
