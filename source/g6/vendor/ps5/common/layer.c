/* layer.c - see layer.h. SPDX-License-Identifier: GPL-3.0-only */
#include "layer.h"

#include <stdlib.h>
#include <string.h>

#define MAX_TILES_XY 4096u   /* 8K is 60 x 34 */

static void tile_put(layer_tile *t) {
    if (t && --t->refs == 0) free(t);
}

static void pic_clear(layer_pic *p) {
    uint32_t n = (uint32_t)p->tiles_x * p->tiles_y;
    if (p->tile) {
        for (uint32_t i = 0; i < n; i++) tile_put(p->tile[i]);
        free(p->tile);
    }
    memset(p, 0, sizeof *p);
}

void layer_init(layer_store *s) { memset(s, 0, sizeof *s); }

void layer_free(layer_store *s) {
    if (s->front.tile) s->version++;  /* consumers must see a clear even if the next connection is delayed */
    pic_clear(&s->front);
    pic_clear(&s->back);
    s->receiving = s->bad = 0;
}

void layer_begin(layer_store *s, const uint8_t *payload, uint32_t len) {
    g6_layer_begin b;
    pic_clear(&s->back);
    s->receiving = 1; s->bad = 0; s->got = 0;
    if (len < sizeof b) { s->bad = 1; return; }
    memcpy(&b, payload, sizeof b);
    uint32_t n = (uint32_t)b.tiles_x * b.tiles_y;
    if (b.format != G6_FMT_RGBA8_PREMUL_SRGB || !b.width || !b.height ||
        b.tiles_x != (b.width + G6_TILE - 1) / G6_TILE || b.tiles_y != (b.height + G6_TILE - 1) / G6_TILE ||
        n > MAX_TILES_XY) { s->bad = 1; return; }
    s->back.set_id = b.set_id;
    s->back.width = b.width; s->back.height = b.height; s->back.tiles_x = b.tiles_x; s->back.tiles_y = b.tiles_y;
    s->back.tile = calloc(n, sizeof *s->back.tile);
    if (!s->back.tile) { s->bad = 1; return; }
    /* incremental: start from the picture on screen when it has the same grid */
    if (!b.full && s->front.tile && s->front.tiles_x == b.tiles_x && s->front.tiles_y == b.tiles_y) {
        for (uint32_t i = 0; i < n; i++) {
            s->back.tile[i] = s->front.tile[i];
            if (s->back.tile[i]) s->back.tile[i]->refs++;
        }
    } else if (!b.full) {
        s->bad = 1;                      /* an increment on a picture we do not have */
    }
}

static layer_tile *tile_decode(uint8_t enc, const uint8_t *data, uint32_t len) {
    layer_tile *t;
    if (enc == G6_ENC_CLEAR) return len ? (layer_tile *)-1 : NULL;
    if (enc == G6_ENC_SOLID) {
        if (len != 4) return (layer_tile *)-1;
        uint32_t px;
        memcpy(&px, data, 4);
        if (!px) return NULL;
        if (!(t = malloc(sizeof *t + 4))) return (layer_tile *)-1;
        t->refs = 1; t->solid = 1; t->px[0] = px;
        return t;
    }
    if (!(t = malloc(sizeof *t + G6_TILE_RAW))) return (layer_tile *)-1;
    t->refs = 1; t->solid = 0;
    if (g6_tile_decode(enc, data, len, t->px)) { free(t); return (layer_tile *)-1; }
    return t;
}

void layer_tiles(layer_store *s, const uint8_t *payload, uint32_t len) {
    g6_tiles_hdr h;
    if (!s->receiving || s->bad) return;
    if (len < sizeof h) { s->bad = 1; return; }
    memcpy(&h, payload, sizeof h);
    if (h.set_id != s->back.set_id) { s->bad = 1; return; }
    uint32_t at = sizeof h;
    for (uint32_t k = 0; k < h.count; k++) {
        g6_tile th;
        if (at + sizeof th > len) { s->bad = 1; return; }
        memcpy(&th, payload + at, sizeof th); at += sizeof th;
        if (th.len > len - at || th.tx >= s->back.tiles_x || th.ty >= s->back.tiles_y) { s->bad = 1; return; }
        layer_tile *t = tile_decode(th.enc, payload + at, th.len);
        at += th.len;
        if (t == (layer_tile *)-1) { s->bad = 1; return; }
        uint32_t i = (uint32_t)th.ty * s->back.tiles_x + th.tx;
        tile_put(s->back.tile[i]);
        s->back.tile[i] = t;
        s->got++; s->tiles++; s->bytes += th.len;
    }
    if (at != len) s->bad = 1;
}

static int valid_lyrics(const g6_lyrics *a, const layer_pic *p) {
    if (a->ease == G6_EASE_SIDE) {
        if (a->y0 >= a->y1 || a->y1 > 16 || a->x1 <= a->x0 || a->x1 - a->x0 > 8 ||
            (a->x0 != 0 && a->x1 != 30) || a->geometry[0] >= 128) return 0;
        /* Every highlight must span one complete cue. No partial masks or shifts outside the grid. */
        unsigned ends = a->geometry[1] | (a->geometry[2] << 8);
        if ((ends >> (a->y1 - 1)) != 1 || (ends & ((1u << a->y0) - 1))) return 0;
        unsigned edges = (ends << 1) | (1u << a->y0);
        unsigned ids[] = {a->old0, a->old1, a->new0, a->new1, a->show0, a->show1, a->next0, a->next1};
        for (unsigned i = 0; i < 8; i++)
            if (ids[i] > 16 || !(edges & (1u << ids[i]))) return 0;
        if ((edges & ((1u << a->old1) - 1)) >> (a->old0 + 1) ||
            (edges & ((1u << a->new1) - 1)) >> (a->new0 + 1)) return 0;
    }
    return p->tile && p->width == 3840 && p->height == 2160 &&
           a->x0 < a->x1 && a->x1 <= p->tiles_x && a->y0 < a->y1 && a->y1 * G6_TILE <= p->height &&
           a->y0 <= a->old0 && a->old0 < a->old1 && a->old1 <= a->y1 &&
           a->y0 <= a->new0 && a->new0 < a->new1 && a->new1 <= a->y1 &&
           a->y0 <= a->show0 && a->show0 <= a->old0 && a->old1 <= a->show1 && a->show1 <= a->y1 &&
           a->y0 <= a->next0 && a->next0 <= a->new0 && a->new1 <= a->next1 && a->next1 <= a->y1 &&
           a->top + G6_TILE <= a->bottom && a->bottom <= p->height &&
           a->from_y >= -2160 && a->from_y <= 2160 && a->to_y >= -2160 && a->to_y <= 2160 &&
           a->duration_ms >= (a->ease == G6_EASE_SIDE ? 1 : 100) && a->duration_ms <= 1000 &&
           a->ease <= G6_EASE_SIDE;
}

int layer_commit(layer_store *s, const uint8_t *payload, uint32_t len, g6_layer_ack *ack) {
    return layer_commit_from(s, &s->front, payload, len, ack);
}

int layer_commit_from(layer_store *s, const layer_pic *base, const uint8_t *payload, uint32_t len, g6_layer_ack *ack) {
    g6_layer_commit c;
    memset(ack, 0, sizeof *ack);
    if (len < sizeof c) goto drop;
    memcpy(&c, payload, sizeof c);
    ack->set_id = c.set_id;
    if (s->bad) goto drop;
    g6_lyrics a = {0};
    if (c.flags & G6_COMMIT_LYRICS) {
        if (len < sizeof c + sizeof a) goto drop;
        memcpy(&a, payload + sizeof c, sizeof a);
        if (!valid_lyrics(&a, a.base_set ? base : &s->back)) goto drop;
    }
    g6_equalizer eq = {0};
    if (c.flags & G6_COMMIT_EQ) {
        size_t off = sizeof c + (a.duration_ms ? sizeof a : 0);
        if (len < off + sizeof eq) goto drop;
        memcpy(&eq, payload + off, sizeof eq);
        const layer_pic *p = a.base_set ? base : &s->back;
        if (p->width != 3840 || p->height != 2160 || eq.scale != 2 || eq.width != 21 * eq.scale ||
            (eq.height != 26 && eq.height != 30 && eq.height != 34) || eq.running > 1 ||
            eq.x + eq.width > p->width || eq.y + eq.height > p->height) goto drop;
        /* Metadata cannot share destination pixels or source rows with scrolling lyrics. */
        if (a.duration_ms && eq.x < a.x1 * G6_TILE && eq.x + eq.width > a.x0 * G6_TILE &&
            ((eq.y < a.bottom && eq.y + eq.height > a.top) ||
             (eq.y / G6_TILE < a.y1 && (eq.y + eq.height - 1) / G6_TILE >= a.y0))) goto drop;
    }
    if (a.base_set) {
        const g6_lyrics *last = &base->lyrics;
        if (s->receiving || c.n_tiles || a.base_set != base->set_id || !last->duration_ms ||
            !base->opacity || !c.opacity || a.x0 != last->x0 || a.x1 != last->x1 ||
            a.y0 != last->y0 || a.y1 != last->y1) goto drop;
        if (base != &s->front) {
            if (s->front.tile) goto drop;
            uint32_t n = (uint32_t)base->tiles_x * base->tiles_y;
            layer_tile **refs = calloc(n, sizeof *refs);
            if (!refs) goto drop;
            for (uint32_t i = 0; i < n; i++) {
                refs[i] = base->tile[i];
                if (refs[i]) refs[i]->refs++;
            }
            s->front = *base;
            s->front.tile = refs;
        }
    } else {
        if (!s->receiving || c.set_id != s->back.set_id || c.n_tiles != s->got) goto drop;
        pic_clear(&s->front);
        s->front = s->back;
        memset(&s->back, 0, sizeof s->back);
        s->receiving = 0;
    }
    s->front.eq = eq;
    s->front.lyrics = a;
    s->front.set_id = c.set_id;
    s->front.opacity = c.opacity;
    s->front.present_at_us = c.present_at_us;
    s->sets++; s->version++;
    ack->status = G6_ACK_STORED;
    return 0;

drop:
    pic_clear(&s->back);
    s->receiving = s->bad = 0;
    s->dropped++;
    ack->status = G6_ACK_DROPPED;
    return -1;
}

uint32_t layer_pixel(const layer_store *s, uint32_t x, uint32_t y) {
    const layer_pic *p = &s->front;
    if (!p->tile || x >= p->width || y >= p->height) return 0;
    const layer_tile *t = p->tile[(y / G6_TILE) * p->tiles_x + x / G6_TILE];
    if (!t) return 0;
    return t->solid ? t->px[0] : t->px[(y % G6_TILE) * G6_TILE + x % G6_TILE];
}

uint32_t layer_copy(const layer_store *s, uint32_t *out) {
    const layer_pic *p = &s->front;
    uint32_t used = 0;
    memset(out, 0, (size_t)p->width * p->height * 4);
    if (!p->tile) return 0;
    for (uint32_t ty = 0; ty < p->tiles_y; ty++)
        for (uint32_t tx = 0; tx < p->tiles_x; tx++) {
            const layer_tile *t = p->tile[ty * p->tiles_x + tx];
            if (!t) continue;
            used++;
            uint32_t x0 = tx * G6_TILE, y0 = ty * G6_TILE;
            uint32_t w = p->width - x0 < G6_TILE ? p->width - x0 : G6_TILE;
            uint32_t h = p->height - y0 < G6_TILE ? p->height - y0 : G6_TILE;
            for (uint32_t y = 0; y < h; y++) {
                uint32_t *row = out + (size_t)(y0 + y) * p->width + x0;
                if (t->solid) for (uint32_t x = 0; x < w; x++) row[x] = t->px[0];
                else memcpy(row, t->px + y * G6_TILE, w * 4);
            }
        }
    return used;
}

int layer_bounds(const layer_store *s, uint32_t *x0, uint32_t *y0, uint32_t *x1, uint32_t *y1) {
    const layer_pic *p = &s->front;
    uint32_t ax = UINT32_MAX, ay = UINT32_MAX, bx = 0, by = 0;
    if (!p->tile) return 0;
    for (uint32_t ty = 0; ty < p->tiles_y; ty++)
        for (uint32_t tx = 0; tx < p->tiles_x; tx++) {
            if (!p->tile[ty * p->tiles_x + tx]) continue;
            if (tx < ax) ax = tx;
            if (ty < ay) ay = ty;
            if (tx + 1 > bx) bx = tx + 1;
            if (ty + 1 > by) by = ty + 1;
        }
    if (ax == UINT32_MAX) return 0;
    *x0 = ax * G6_TILE; *y0 = ay * G6_TILE;
    *x1 = bx * G6_TILE < p->width ? bx * G6_TILE : p->width;
    *y1 = by * G6_TILE < p->height ? by * G6_TILE : p->height;
    return 1;
}
