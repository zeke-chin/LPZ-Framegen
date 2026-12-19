/* g6sp.h - wire format between the PS5 payload and the server. See PROTOCOL.md.
 * Little endian, no implicit padding: every struct is checked with _Static_assert and mirrored by the format strings
 * in server/gta6srv/protocol.py (tests/test_protocol_c.py compares both). SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6SP_H
#define G6SP_H

#include <stdint.h>
#include <string.h>

#define G6SP_MAGIC        0x50533647u   /* "G6SP" */
#define G6SP_VERSION      1
#define G6SP_PORT         47990
#define G6SP_MAX_PAYLOAD  (1u << 20)

enum g6_type {
    G6_HELLO = 0x01, G6_DISPLAY = 0x02, G6_CONFIG = 0x03, G6_PING = 0x04, G6_PONG = 0x05, G6_LOG = 0x06,
    G6_RADIO = 0x10, G6_WAVES = 0x11,
    G6_AUDIO = 0x20,
    G6_LAYER_BEGIN = 0x30, G6_TILES = 0x31, G6_LAYER_COMMIT = 0x32, G6_LAYER_ACK = 0x33,
};

enum { G6_ROLE_PS5 = 1, G6_ROLE_SERVER = 2 };
enum { G6_CAP_RADIO = 1, G6_CAP_WAVES = 2, G6_CAP_AUDIO = 4, G6_CAP_LAYER = 8, G6_CAP_VERIFIED = 16,
       G6_CAP_PRESENT = 64 };

typedef struct {
    uint32_t magic;
    uint16_t version, type;
    uint32_t length, seq;
    uint64_t t_us;
} g6_frame;

typedef struct {
    uint32_t role, caps;
    char title[12];          /* "PPSA38500", NUL padded */
    char game_version[12];   /* verified version, "unknown", "unsupported" or empty (idle) */
    char build[32];          /* sender's build string */
} g6_hello;

typedef struct {
    uint16_t width, height;
    uint8_t hdr;             /* 0 SDR, 1 HDR10 (PQ, BT.2020) */
    uint8_t tile_log2;       /* 7: 128 x 128 tiles */
    uint16_t max_tiles;      /* how many tiles the PS5 can hold per picture, 0 = no limit */
    uint32_t flags;
} g6_display;

typedef struct {
    uint8_t radio, nearby, waves, audio;   /* 1 = report it */
    uint16_t radio_period_ms, waves_period_ms;
    uint32_t flags;
} g6_config;

/* Optional tail of CONFIG. Older reports copy only g6_config and ignore it. 0 keeps the built-in 203 nit white. */
typedef struct {
    uint16_t hdr_white_nits;   /* subtitle white in HDR10, cd/m2 */
    uint16_t reserved;
} g6_config_ext;

typedef struct { uint64_t t0, t1; } g6_ping;

typedef struct {
    uint32_t clock_ms;
    uint8_t on, n_items;
    int16_t station;
    uint16_t n_stations, flags;
} g6_radio_hdr;

enum { G6_RADIO_SLOT = 1, G6_RADIO_VOICE = 2 };
enum { G6_SRC_PLAYER = 0, G6_SRC_NEARBY = 1 };
typedef struct {
    uint8_t type, src;
    int16_t station;
    uint32_t clip, pos_ms, ctx, take, dur_ms;
    uint16_t priority, flags;
    uint32_t reserved;
} g6_radio_item;

typedef struct { uint32_t n, flags; } g6_waves_hdr;

enum { G6_WAVE_STEM = 0, G6_WAVE_SPEECH = 1 };
enum { G6_WF_SAME = 1, G6_WF_ON_RATE = 2, G6_WF_ROUTED = 4, G6_WF_PAD = 8 };
typedef struct {
    uint16_t slot;
    uint8_t mode, flags;
    uint16_t bank;
    int16_t stream_index;
    uint32_t stream_id, duration_ms, position_ms, rate;
    uint8_t channels, group;
    uint16_t refs;
    float peak;
} g6_wave;

enum { G6_PCM_S16 = 1, G6_PCM_F32 = 2 };
typedef struct {
    uint32_t rate;
    uint8_t channels, format;
    uint16_t frames;
    uint64_t sample_index;
} g6_audio_hdr;

#define G6_TILE      128
#define G6_TILE_PX   (G6_TILE * G6_TILE)
#define G6_TILE_RAW  (G6_TILE_PX * 4)
enum { G6_FMT_RGBA8_PREMUL_SRGB = 1 };
enum { G6_ENC_CLEAR = 0, G6_ENC_SOLID = 1, G6_ENC_RAW = 2, G6_ENC_RLE = 3 };

typedef struct {
    uint32_t set_id;
    uint16_t width, height, tiles_x, tiles_y;
    uint8_t full, format;
    uint16_t n_tiles;
} g6_layer_begin;

typedef struct { uint32_t set_id; uint16_t count, reserved; } g6_tiles_hdr;
typedef struct { uint16_t tx, ty; uint8_t enc, reserved; uint16_t reserved2; uint32_t len; } g6_tile;

typedef struct {
    uint32_t set_id;
    uint16_t n_tiles;
    uint8_t opacity, flags;
    uint64_t present_at_us;
} g6_layer_commit;

/* DISPLAY.flags bit 0 already means guessed geometry. */
enum { G6_DISPLAY_SCALE = 8, G6_EASE_SIDE = 2 };
enum { G6_DISPLAY_LYRICS = 2, G6_COMMIT_LYRICS = 1, G6_EASE_SMOOTH = 1 };
typedef struct {
    uint64_t start_us;
    uint32_t base_set;      /* nonzero: standalone COMMIT against the named front picture */
    int16_t from_y, to_y;
    uint16_t top, bottom, duration_ms;
    uint8_t ease, active, idle;
    uint8_t x0, x1, y0, y1, old0, old1, new0, new1; /* half-open tile intervals */
    uint8_t show0, show1, next0, next1; /* visible rows at the two endpoints */
    uint8_t geometry[3]; /* SIDE: edge inset, LE mask of final tile rows. Otherwise zero. */
} g6_lyrics;

enum { G6_DISPLAY_EQ = 4, G6_COMMIT_EQ = 2 };
typedef struct {
    uint32_t start_ms;     /* low PS5 monotonic milliseconds, stable across lyric changes */
    uint16_t x, y;
    uint8_t width, height, scale, running;
} g6_equalizer;

enum { G6_ACK_SHOWN = 0, G6_ACK_DROPPED = 1, G6_ACK_STORED = 2 };
typedef struct { uint32_t set_id, status; uint64_t shown_at_us; } g6_layer_ack;

_Static_assert(sizeof(g6_frame) == 24, "g6_frame");
_Static_assert(sizeof(g6_hello) == 64, "g6_hello");
_Static_assert(sizeof(g6_display) == 12, "g6_display");
_Static_assert(sizeof(g6_config) == 12, "g6_config");
_Static_assert(sizeof(g6_config_ext) == 4, "g6_config_ext");
_Static_assert(sizeof(g6_ping) == 16, "g6_ping");
_Static_assert(sizeof(g6_radio_hdr) == 12, "g6_radio_hdr");
_Static_assert(sizeof(g6_radio_item) == 32, "g6_radio_item");
_Static_assert(sizeof(g6_waves_hdr) == 8, "g6_waves_hdr");
_Static_assert(sizeof(g6_wave) == 32, "g6_wave");
_Static_assert(sizeof(g6_audio_hdr) == 16, "g6_audio_hdr");
_Static_assert(sizeof(g6_layer_begin) == 16, "g6_layer_begin");
_Static_assert(sizeof(g6_tiles_hdr) == 8, "g6_tiles_hdr");
_Static_assert(sizeof(g6_tile) == 12, "g6_tile");
_Static_assert(sizeof(g6_layer_commit) == 16, "g6_layer_commit");
_Static_assert(sizeof(g6_equalizer) == 12, "g6_equalizer");
_Static_assert(sizeof(g6_lyrics) == 40, "g6_lyrics");
_Static_assert(sizeof(g6_layer_ack) == 16, "g6_layer_ack");
#if defined(__BYTE_ORDER__) && __BYTE_ORDER__ != __ORDER_LITTLE_ENDIAN__
#error "g6sp assumes a little-endian host"
#endif

static inline void g6_frame_init(g6_frame *f, uint16_t type, uint32_t length, uint32_t seq, uint64_t t_us) {
    f->magic = G6SP_MAGIC; f->version = G6SP_VERSION; f->type = type; f->length = length; f->seq = seq; f->t_us = t_us;
}
/* 0 = usable header; -1 = wrong magic/version or oversized payload (drop the connection) */
static inline int g6_frame_check(const g6_frame *f) {
    return f->magic == G6SP_MAGIC && f->version == G6SP_VERSION && f->length <= G6SP_MAX_PAYLOAD ? 0 : -1;
}

/* Decode one tile's data into 16384 premultiplied RGBA8 pixels (as u32, memory order R,G,B,A).
 * 0 = ok, -1 = malformed (wrong size, runs past the end, too many or too few pixels). */
static inline int g6_tile_decode(uint8_t enc, const uint8_t *data, uint32_t len, uint32_t *out) {
    uint32_t px, i;
    switch (enc) {
    case G6_ENC_CLEAR:
        if (len) return -1;
        memset(out, 0, G6_TILE_RAW);
        return 0;
    case G6_ENC_SOLID:
        if (len != 4) return -1;
        memcpy(&px, data, 4);
        for (i = 0; i < G6_TILE_PX; i++) out[i] = px;
        return 0;
    case G6_ENC_RAW:
        if (len != G6_TILE_RAW) return -1;
        memcpy(out, data, G6_TILE_RAW);
        return 0;
    case G6_ENC_RLE: {
        uint32_t at = 0, o = 0;
        while (at < len) {
            uint8_t h = data[at++];
            uint32_t n = (uint32_t)(h & 0x7F) + 1;
            if (o + n > G6_TILE_PX) return -1;
            if (h & 0x80) {
                if (at + 4 > len) return -1;
                memcpy(&px, data + at, 4); at += 4;
                for (i = 0; i < n; i++) out[o++] = px;
            } else {
                if (at + 4 * n > len) return -1;
                memcpy(out + o, data + at, 4 * n); at += 4 * n; o += n;
            }
        }
        return o == G6_TILE_PX ? 0 : -1;
    }
    default:
        return -1;
    }
}

#endif
