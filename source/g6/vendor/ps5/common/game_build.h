/* Build fingerprints shared by g6-report and the overlay loader. From gtavi-ps5-native-subs.
 * SPDX-License-Identifier: GPL-3.0-or-later */
#ifndef G6_GAME_BUILD_H
#define G6_GAME_BUILD_H

#include <string.h>
#include <sys/types.h>
#include "../overlay/gtavi_handoff.h"

enum game_build { GAME_IDLE, GAME_UNKNOWN, GAME_UNSUPPORTED, GAME_VERIFIED };

static const uint8_t build_sig1[] = {0x48, 0x89, 0xdf, 0x4c, 0x89, 0xe6, 0x41, 0x88, 0x84, 0x24,
                                   0x2c, 0x04, 0,    0,    0xe8, 0x24, 8,    0,    0};
static const uint8_t build_sig2[] = {0x83, 0xbb, 0x88, 0x0c, 0, 0, 0, 0xc6, 5, 0xcd, 0x17, 0xf6, 7, 1};
#ifdef LPZ_G6
/* LPZ's own gfx_refl (shared/gfx_extra.h REFL_FIX, on in the Recommended preset) rewrites the first 7 bytes of the
 * second signature (RVA 0x3f73f11) to `cmp eax,eax; nop x5`. Accept that form too, or subtitles turn off silently
 * whenever reflections are lowered. */
static const uint8_t build_sig2_refl[] = {0x39, 0xc0, 0x90, 0x90, 0x90, 0x90, 0x90, 0xc6, 5, 0xcd, 0x17, 0xf6, 7, 1};
#endif

static inline enum game_build check_build(pid_t pid, uintptr_t base,
                                          int (*read_at)(pid_t, uintptr_t, void *, size_t)) {
    uint8_t a[sizeof build_sig1], b[sizeof build_sig2];
    if (!base) return GAME_UNKNOWN;
    if (base != GTAVI_EBOOT_BASE) return GAME_UNSUPPORTED;
    if (read_at(pid, base + GTAVI_RVA_SIG1, a, sizeof a) ||
        read_at(pid, base + GTAVI_RVA_SIG2, b, sizeof b)) return GAME_UNKNOWN;
    if (memcmp(a, build_sig1, sizeof a)) return GAME_UNSUPPORTED;
#ifdef LPZ_G6
    if (memcmp(b, build_sig2, sizeof b) && memcmp(b, build_sig2_refl, sizeof b)) return GAME_UNSUPPORTED;
#else
    if (memcmp(b, build_sig2, sizeof b)) return GAME_UNSUPPORTED;
#endif
    return GAME_VERIFIED;
}

#endif
