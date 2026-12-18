// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include <stdint.h>

// Only the LPZ allocator owns this tail. The report worker never sees a GPU address.
#define G6_EXTRA_BYTES (76ull << 20)
#define G6_HISTORY_BYTES (32u << 20)
#define G6_SURFACE_BYTES 0x1fe0000u
#define G6_CAPACITY 48u
#define G6_BANKS 3u
#define G6_MAX_JOBS 52u
#define G6_CLOCK (G6_POST + 4u)
#define G6_BANK_BYTES 0x3c0000u
#define G6_TABLE 0x10000u
#define G6_TABLE_STEP 0x800u
#define G6_PIXELS 0x20000u
#define G6_POST 0x4000u
#define G6_LATCH 0x4100u
#define G6_DONE 0x4200u
#define G6_CLEAN 0xc00000u
#define G6_SERVER "/data/gta6-subs-ps5/server.txt"
#define G6_ENABLE "/data/lpz/subtitles-on"
_Static_assert(G6_PIXELS + G6_BANKS * G6_BANK_BYTES <= G6_CLEAN, "tile storage");
_Static_assert(G6_CLEAN + 2ull * G6_HISTORY_BYTES <= G6_EXTRA_BYTES, "clean 4K history");
_Static_assert(G6_SURFACE_BYTES <= G6_HISTORY_BYTES, "4K pitch");


static inline uint32_t g6_pixels(unsigned bank) { return G6_PIXELS + bank * G6_BANK_BYTES; }
static inline uint32_t g6_table(unsigned bank) { return G6_TABLE + bank * G6_TABLE_STEP; }
#define G6_GATE 0x4300u
#ifndef G6_PORT
#define G6_PORT 47994
#endif
_Static_assert(G6_GATE == 17152 && G6_TABLE == 65536 && G6_TABLE_STEP == 2048 &&
               G6_CAPACITY == 48 && G6_BANKS == 3, "subs_blend_cs.ll ABI");
