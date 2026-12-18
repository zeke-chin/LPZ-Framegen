// SPDX-License-Identifier: GPL-3.0-only
#include "bridge.h"
#include "game.h"
#include "net.h"
#include "overlay.h"
#include "ovl_layer.h"
#include "hdr_lut.h"

static g6_picture pic;
static ovl_swizzle sw;
static ovl_job jobs[G6_CAPACITY];
static unsigned id, version;
static int fresh;
#ifndef G6_EMBEDDED
static int fd = -1;
static uint64_t retry, heartbeat;
#endif

void overlay_stop(void) {
#ifndef G6_EMBEDDED
    if (fd >= 0) close(fd);
    fd = -1;
#endif
    if (id) net_wait_for_display(0);
    id = 0;
}

static unsigned connect_output(uint64_t t) {
#ifdef G6_EMBEDDED
    (void)t;
    return g6_output();
#else
    if (fd >= 0) return id;
    if (t < retry) return 0;
    retry = t + 500;
    struct sockaddr_in a = g6_local();
    g6_hello_local h;
    fd = socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0 || g6_limits(fd) || connect(fd, (struct sockaddr *)&a, sizeof a) ||
        g6_io(fd, &h, sizeof h, 0) || h.magic != G6_LOCAL_MAGIC || h.pid != (unsigned)g_pid || !(h.id & 1)) {
        overlay_stop();
        return 0;
    }
    return h.id;
#endif
}

uint16_t overlay_poll(uint64_t t, uint8_t *hdr) {
    unsigned target = connect_output(t);
    if (!target) { overlay_stop(); return 0; }
    if (id != target) {
        ovl_swizzle_init(&sw);
        id = target;
        fresh = 1;
        net_wait_for_display(1);
    }
    *hdr = (id >> 1) & 1;
    net_layer_lock();
    uint32_t v = g_layer.version;
    const layer_pic *p = &g_layer.front;
    // A newly zeroed output has nothing to clear. During loading LPZ may
    // legitimately submit no real frames for longer than an ACK deadline.
    uint32_t changed = version != v || (fresh && p->tile);
    if (!p->tile) fresh = 0;
    int n = 0;
    if (changed) {
        // Game time and G6SP presentation times both use PS5 CLOCK_MONOTONIC.
        if (p->present_at_us > t * 1000) changed = 0;
        else {
            version = v;
            fresh = 0;
            n = p->tile && (p->width != 3840 || p->height != 2160) ? -1 :
                ovl_pack_layer(p, &sw, *hdr ? &hdr_lut : NULL, 0, G6_CAPACITY, jobs, pic.pixels);
        }
    }
    net_layer_unlock();
    if (n < 0) { net_layer_presented(v, 0); n = 0; }
    uint64_t shown = 0;
    if (changed) {
        pic.h = (g6_header){.count = (unsigned)n, .opacity = n ? jobs[0].k : 0};
        for (int j = 0; j < n; ++j) pic.h.index[j] = jobs[j].dst_off / OVL_TILE_BYTES;
    }
#ifdef G6_EMBEDDED
    int failed = changed && g6_submit(&pic, id, &shown);
#else
    if (!changed && t < heartbeat) return G6_CAPACITY;
    heartbeat = t + 200;
    int failed = g6_io(fd, &changed, sizeof changed, 1) ||
                 (changed && g6_body(fd, &pic, *hdr, 1)) || g6_io(fd, &shown, sizeof shown, 0);
#endif
    if (changed) net_layer_presented(v, failed ? 0 : shown);
    if (failed) { overlay_stop(); return 0; }
    return G6_CAPACITY;
}
