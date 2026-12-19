// SPDX-License-Identifier: GPL-3.0-only
#include "bridge.h"
#include "game.h"
#include "net.h"
#include "overlay.h"
#include "ovl_layer.h"
#include "hdr_lut.h"

/* hdr_lut with the configured subtitle white (CONFIG tail). The server resyncs after a change. */
static const ovl_lut *hdr_table(void) {
    static ovl_lut lut;
    static int ready;
    if (!ready) { lut = hdr_lut; ready = 1; }
    ovl_lut_white(&lut, net_hdr_white());
    return &lut;
}

static unsigned id, version;
static g6_picture pic;
static ovl_swizzle sw;
#ifdef G6_EMBEDDED
static unsigned offered, last_set, last_id;
uint32_t overlay_display_flags(void) { return id ? G6_DISPLAY_LYRICS | G6_DISPLAY_EQ | G6_DISPLAY_SCALE : 0; }
int overlay_staged(void) { return offered != 0; }
#else
static ovl_job jobs[G6_CAPACITY];
uint32_t overlay_display_flags(void) { return 0; }
int overlay_staged(void) { return 0; }
#endif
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
#ifdef G6_EMBEDDED
    if (offered) {
        uint64_t shown;
        if (!g6_collect(&shown)) {
            if (!id || id != g6_output()) { overlay_stop(); return 0; }
            *hdr = (id >> 1) & 1;
            return G6_CAPACITY;
        }
        last_set = shown ? pic.set_id : 0;
        last_id = offered;
        offered = 0;
        net_layer_presented(pic.version, shown);
    }
#endif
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
#ifdef G6_EMBEDDED
    int n = 0;
    if (changed) {
        version = v;
        fresh = 0;
        pic.due = p->present_at_us;
        pic.version = v;
        pic.set_id = p->set_id;
        pic.reuse = last_id == id && p->lyrics.base_set == last_set ? last_set : 0;
        pic.animated = p->lyrics.duration_ms || p->eq.running;
        n = p->tile && (p->width != 3840 || p->height != 2160) ? -1 :
            ovl_pack_layer(p, &sw, *hdr ? hdr_table() : NULL, 0, G6_CAPACITY, pic.jobs,
                           pic.reuse ? NULL : pic.pixels);
        pic.scaled = n >= 0 && p->lyrics.ease == G6_EASE_SIDE;
        if (n >= 0) {
            pic.h.count = (unsigned)n;
            // As in the G6OV writer: the scale map is built before the equalizer jobs are appended.
            if (pic.scaled) ovl_scale_jobs(p, pic.jobs, (unsigned)n, pic.scale_map);
            pic.njobs = (unsigned)n + ovl_equalizer_jobs(p, pic.jobs, n, *hdr);
        }
    }
    net_layer_unlock();
    if (changed) {
        if (n < 0) {
            net_layer_presented(v, 0);
            pic.njobs = pic.h.count = pic.reuse = pic.set_id = pic.animated = pic.scaled = 0;
            pic.due = 0;
        }
        offered = id;
        g6_offer(&pic, id);
    }
#else
    int n = 0;
    if (changed) {
        // Game time and G6SP presentation times both use PS5 CLOCK_MONOTONIC.
        if (p->present_at_us > t * 1000) changed = 0;
        else {
            version = v;
            fresh = 0;
            n = p->tile && (p->width != 3840 || p->height != 2160) ? -1 :
                ovl_pack_layer(p, &sw, *hdr ? hdr_table() : NULL, 0, G6_CAPACITY, jobs, pic.pixels);
        }
    }
    net_layer_unlock();
    if (n < 0) { net_layer_presented(v, 0); n = 0; }
    uint64_t shown = 0;
    if (changed) {
        pic.h = (g6_header){.count = (unsigned)n, .opacity = n ? jobs[0].k : 0};
        for (int j = 0; j < n; ++j) pic.h.index[j] = jobs[j].dst_off / OVL_TILE_BYTES;
    }
    if (!changed && t < heartbeat) return G6_CAPACITY;
    heartbeat = t + 200;
    int failed = g6_io(fd, &changed, sizeof changed, 1) ||
                 (changed && g6_body(fd, &pic, *hdr, 1)) || g6_io(fd, &shown, sizeof shown, 0);
    if (changed) net_layer_presented(v, failed ? 0 : shown);
    if (failed) { overlay_stop(); return 0; }
#endif
    return G6_CAPACITY;
}
