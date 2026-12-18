// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "layout.h"
#include "ovl_tile.h"
#include <stdint.h>
#include <sys/types.h>

// Only tile indices and opacity cross the process boundary. LPZ supplies all offsets.
typedef struct {
    uint32_t count, opacity;
    uint16_t index[G6_CAPACITY];
} g6_header;
typedef struct {
    g6_header h;
    uint32_t pixels[G6_BANK_BYTES / 4];
} g6_picture;
_Static_assert(sizeof(ovl_job) == 32 && sizeof(ovl_job) * G6_CAPACITY <= G6_TABLE_STEP, "jobs");
_Static_assert(sizeof(g6_picture) - sizeof(g6_header) == G6_BANK_BYTES, "tile bank");

static inline int g6_valid(const g6_header *p) {
    if (p->count > G6_CAPACITY || p->opacity > 256) return 0;
    for (unsigned j = 0; j < p->count; ++j)
        if (p->index[j] >= G6_SURFACE_BYTES / OVL_TILE_BYTES ||
            (j && p->index[j] <= p->index[j-1])) return 0;
    return 1;
}

// Control thread only. An output ID includes the epoch, HDR bit and enable bit.
void g6_set_output(unsigned id, pid_t pid);
unsigned g6_output(void);
const g6_picture *g6_take(unsigned *id);
void g6_finish(uint64_t shown_us);
int g6_start(void);
