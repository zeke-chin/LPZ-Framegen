// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "layout.h"
#include "game_build.h"
#define G6_POOL_BYTES (160ull << 20)
static int g6_read(pid_t pid, uintptr_t addr, void *dst, size_t size) {
    return kernel_proc_copyout(pid, (intptr_t)addr, dst, size);
}
static int g6_requested(pid_t pid) {
    app_info_t info = {0};
    return !access(G6_ENABLE, F_OK) && !access(G6_SERVER, R_OK) &&
           !sceKernelGetAppInfo(pid, &info) && !memcmp(info.title_id, GTAVI_TITLE_ID, sizeof GTAVI_TITLE_ID) &&
           check_build(pid, BASE, g6_read) == GAME_VERIFIED;
}
