// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "layout.h"
#include "game_build.h"
#define G6_POOL_BYTES (160ull << 20)
static int g6_read(pid_t pid, uintptr_t addr, void *dst, size_t size) {
    return kernel_proc_copyout(pid, (intptr_t)addr, dst, size);
}
/* LPZ's app_info_t puts title_id 4 bytes past the real field (its own check only looks for "38500"), so look for the
 * whole title anywhere in the record, as g6-report's title_of() does */
static int g6_title_ok(pid_t pid) {
    union { app_info_t ai; uint8_t b[0x100]; } u;
    const size_t n = sizeof GTAVI_TITLE_ID - 1;
    memset(&u, 0, sizeof u);
    if (sceKernelGetAppInfo(pid, &u.ai)) return 0;
    for (size_t i = 0; i + n <= sizeof u.b; i++)
        if (!memcmp(u.b + i, GTAVI_TITLE_ID, n)) return 1;
    return 0;
}
static int g6_requested(pid_t pid) {
    return !access(G6_ENABLE, F_OK) && !access(G6_SERVER, R_OK) && g6_title_ok(pid) &&
           check_build(pid, BASE, g6_read) == GAME_VERIFIED;
}
