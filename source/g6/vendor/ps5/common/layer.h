/* layer.h - the subtitle mask as received from the server (LAYER_BEGIN / TILES / LAYER_COMMIT), double buffered.
 * Plain C with no PS5 dependency, so tests/c builds it on the host against the server's encoder.
 *
 * Tiles are kept sparse: a transparent tile is NULL, a solid one stores one pixel, the rest 128 x 128 premultiplied
 * RGBA8 (memory order R,G,B,A). Tiles are reference counted, so an incremental set shares the unchanged ones with
 * the picture on screen. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_LAYER_H
#define G6_LAYER_H

#include <stdint.h>
#include "g6sp.h"

typedef struct layer_tile {
    int refs;
    uint8_t solid;           /* 1: every pixel is px[0] */
    uint32_t px[];           /* 1 or G6_TILE_PX pixels */
} layer_tile;

typedef struct {
    uint32_t set_id;
    uint16_t width, height, tiles_x, tiles_y;
    layer_tile **tile;       /* tiles_x * tiles_y, row major; NULL = transparent */
    uint8_t opacity;
    uint64_t present_at_us;
    g6_equalizer eq;      /* width == 0 hides the bars */
    g6_lyrics lyrics;        /* duration_ms == 0 for an ordinary static picture */
} layer_pic;

typedef struct {
    layer_pic front;         /* what is (or would be) on screen */
    layer_pic back;          /* the set being received */
    int receiving, bad;
    uint32_t got;            /* tiles received for the back set */
    uint32_t sets, dropped, tiles, bytes;   /* counters */
    uint32_t version;        /* incremented on commit and on clearing a committed picture at disconnect */
} layer_store;

void layer_init(layer_store *s);
void layer_free(layer_store *s);

/* payload = the message body; len its size. Malformed input marks the set bad (it is dropped at commit). */
void layer_begin(layer_store *s, const uint8_t *payload, uint32_t len);
void layer_tiles(layer_store *s, const uint8_t *payload, uint32_t len);
/* swaps the back set to the front when it is complete; fills ack (status STORED, or DROPPED) and returns 0 when
 * the picture changed, -1 otherwise */
int layer_commit(layer_store *s, const uint8_t *payload, uint32_t len, g6_layer_ack *ack);

/* Scheduled parameter-only commits can reference the preceding, still-pending picture.
 * Keep the source immutable for this call. The destination acquires its own tile references. */
int layer_commit_from(layer_store *s, const layer_pic *base, const uint8_t *payload, uint32_t len, g6_layer_ack *ack);

/* the front picture's pixel at (x, y), premultiplied RGBA8 as u32; 0 outside or transparent */
uint32_t layer_pixel(const layer_store *s, uint32_t x, uint32_t y);
/* copies the front picture into out (width * height u32, row major); returns the number of non-transparent tiles */
uint32_t layer_copy(const layer_store *s, uint32_t *out);
/* bounding box of the non-transparent tiles in pixels; 0 when the picture is empty */
int layer_bounds(const layer_store *s, uint32_t *x0, uint32_t *y0, uint32_t *x1, uint32_t *y1);

#endif
