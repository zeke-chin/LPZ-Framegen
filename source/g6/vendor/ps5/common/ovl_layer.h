/* Pack a committed G6SP picture into local tile buffers. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_OVL_LAYER_H
#define G6_OVL_LAYER_H

#include "layer.h"
#include "ovl_tile.h"

/* The caller owns capacity jobs and capacity colour tiles, followed (in HDR) by capacity alpha tiles.
 * set_off is the byte offset of the first colour tile in the containing buffer. Pass NULL for hdr in SDR.
 * For a validated lyrics reuse, set may be NULL to rebuild only the job table.
 * Keep the picture immutable for the call. Returns the job count (zero clears the picture), or -1 for an
 * incompatible picture, offset overflow or insufficient capacity. On error both outputs stay untouched. */
int ovl_pack_layer(const layer_pic *pic, const ovl_swizzle *sw, const ovl_lut *hdr,
                   uint32_t set_off, uint32_t capacity, ovl_job *jobs, uint32_t *set);

/* Repartition lyric jobs by cue. The slot map follows the final job (including EQ jobs). */
void ovl_scale_jobs(const layer_pic *pic, ovl_job *jobs, unsigned n, uint8_t map[OVL_SCALE_MAP]);

/* After packing, provide n + OVL_EQ_EXTRA slots. Returns the number of procedural-only jobs appended. */
unsigned ovl_equalizer_jobs(const layer_pic *pic, ovl_job *jobs, unsigned n, int hdr);

#endif
