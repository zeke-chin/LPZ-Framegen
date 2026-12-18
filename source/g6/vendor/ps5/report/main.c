/* LPZ adaptation of gta6-subs-ps5 296aacf. No game patches or loader.
 * SPDX-License-Identifier: GPL-3.0-only */
#include "audio.h"
#include "game.h"
#include "net.h"
#include "overlay.h"
#include "layout.h"
#include "radio.h"
#include "util.h"
#include "waves.h"

#include <arpa/inet.h>
#include <netinet/in.h>
#include <stdatomic.h>
#include "client.h"
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#ifndef LOCK_PORT
#define LOCK_PORT   47993           /* bound on 127.0.0.1 while running: a second copy exits */
#endif
#define SERVER_TXT  G6_ROOT "/server.txt"

static int lock_fd = -1;
static net_opts options;
static atomic_int quit;
int g6_stopping(void) { return atomic_load(&quit); }
void g6_request_stop(void) { atomic_store(&quit, 1); }

// Only the owner consumes the marker. The report thread checks it at safe
// points and releases capture before dropping the single-instance lock.
static int stopping(void) {
    static uint64_t next_check;
    if (quit) return 1;
    uint64_t t = now_ms();
    if (t >= next_check) {
        next_check = t + 200;
        if (!unlink(G6_ROOT "/stop")) g6_request_stop();
    }
    return quit;
}

static int single_instance(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    if (fd < 0) return -1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    if (bind(fd, (struct sockaddr *)&a, sizeof a) || listen(fd, 1)) { close(fd); return -1; }
    lock_fd = fd;
    return 0;
}

static int alive(void) { return game_active(g_pid); }

static void send_display(const g6_display *d) {
    net_send(G6_DISPLAY, d, sizeof *d, 0);
    lg("display %ux%u %s max_tiles=%u lyrics=%u eq=%u scale=%u", d->width, d->height, d->hdr ? "HDR" : "SDR",
       d->max_tiles, !!(d->flags & G6_DISPLAY_LYRICS), !!(d->flags & G6_DISPLAY_EQ), !!(d->flags & G6_DISPLAY_SCALE));
}

static void memory_session(void) {
    static radio_msg rm;
    static waves_msg wm;
    uint64_t t_radio = 0, t_waves = 0, t_vm = 0, t_alive = 0, t_disp = 0, t_stat = 0;
    uint32_t gen = 0;
    int have_waves = 0, have_radio = 0, reporting = 0;
    uint64_t t_init = 0;
    g6_display display = {0};

    while (!stopping()) {
        uint64_t t = now_ms();
        if (t - t_alive >= 100) { t_alive = t; if (!alive()) break; }
        uint8_t hdr = 0;
        uint16_t capacity = overlay_poll(t, &hdr);
        if (!capacity) {
            if (reporting) {
                net_game(GAME_IDLE);
                audio_stop();
                reporting = 0;
                gen = 0;
            }
            usleep(50000);
            continue;
        }
        if (!reporting) {
            net_game(GAME_VERIFIED);
            if ((options.caps & G6_CAP_AUDIO) && audio_start(g_pid)) net_log("audio: cannot start capture thread");
            reporting = 1;
        }
        if (!net_connected()) { usleep(50000); continue; }
        if (t - t_vm >= (have_radio ? 10000u : 1000u)) {
            t_vm = t;
            vm_refresh();
            if (!have_waves) have_waves = !waves_init();
        }
        if (!have_radio && t - t_init >= 1000) { t_init = t; have_radio = !radio_init(); }
        if (net_connected()) {
            uint32_t connection = net_generation();
            if (gen != connection || capacity != display.max_tiles || (capacity && hdr != display.hdr) ||
                t - t_disp >= 5000) {
                g6_display next = {3840, 2160, hdr, 7, capacity, overlay_display_flags()};
                if (gen != connection || memcmp(&next, &display, sizeof next)) send_display(&next);
                display = next;
                gen = connection;
                t_disp = t;
            }
            if (have_radio && g_cfg.radio && t - t_radio >= g_cfg.radio_period_ms) {
                t_radio = t;
                uint32_t n = radio_read(&rm, g_cfg.nearby);
                net_send(G6_RADIO, &rm, n, 0);
            }
            if (have_waves && g_cfg.waves && t - t_waves >= g_cfg.waves_period_ms) {
                t_waves = t;
                uint32_t n = waves_read(&wm, now_us());
                net_send(G6_WAVES, &wm, n, 0);
            }
            if (t - t_stat >= 60000) {
                const waves_stats *ws = waves_get_stats();
                const audio_stats *as = audio_get_stats();
                const net_stats *ns = net_get_stats();
                t_stat = t;
                net_log("stats: waves active %u keys %u timed %u layout-fail %u | audio reads %llu sent %llu empty %llu "
                        "restarts %llu | net out %llu KB in %llu KB rtt %u us | layer sets %u dropped %u",
                        ws->active, ws->keys, ws->timed, ws->layout_failures, (unsigned long long)as->reads,
                        (unsigned long long)as->sent_frames, (unsigned long long)as->empty,
                        (unsigned long long)as->restarts, (unsigned long long)(ns->sent_bytes >> 10),
                        (unsigned long long)(ns->recv_bytes >> 10), ns->rtt_us, g_layer.sets, g_layer.dropped);
            }
        }
        usleep(overlay_staged() ? 2000 : 10000);
    }
    overlay_stop();
    if (display.max_tiles && net_connected()) {
        display.flags = 0;
        display.max_tiles = 0;
        send_display(&display);
    }
}

static void session(void) {
    uint64_t start = now_ms();
    enum game_build build;
    do {
        if (!alive() || stopping()) return;
        g_base = eboot_base(g_pid);
        build = game_verify(g_pid, g_base);
        if (build != GAME_UNKNOWN) break;
        usleep(100000);
    } while (now_ms() - start < 5000);

    if (build == GAME_VERIFIED) {
        memory_session();
    } else {
        net_game(build);
        if ((options.caps & G6_CAP_AUDIO) && audio_start(g_pid)) net_log("audio: cannot start capture thread");
        net_log("game pid %d: %s, audio only", (int)g_pid,
                build == GAME_UNKNOWN ? "cannot read build signatures" : "base or build signatures do not match");
        while (!stopping() && alive()) usleep(100000);
    }
    audio_stop();
    net_game(GAME_IDLE);
    g_base = 0;
    net_log("game closed");
}

void g6_report_close(void) {
    audio_stop();
    audio_close();
    net_stop();
    lg("stopped: capture released");
#ifndef G6_EMBEDDED
    unlink(G6_ROOT "/report-pid.txt");
#endif
    if (lock_fd >= 0) close(lock_fd);
    lock_fd = -1;
}

int g6_report_init(void) {
    if (single_instance()) return 0;
    mkdir(G6_ROOT, 0777);
    log_open(G6_ROOT "/report.log");
    if (net_read_server(SERVER_TXT, &options)) {
        lg("invalid or missing server.txt");
        g6_report_close();
        return 0;
    }
    unlink(G6_ROOT "/stop");
    options.caps = G6_CAP_RADIO | G6_CAP_WAVES | G6_CAP_LAYER;
#ifdef G6_EMBEDDED
    options.caps |= G6_CAP_PRESENT;
#else
    FILE *pf = fopen(G6_ROOT "/report-pid.txt", "w");
    if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }
#endif
    if (!audio_init()) options.caps |= G6_CAP_AUDIO;
    else lg("audio unavailable, continuing with radio and waves");
    return 1;
}

void *g6_report_thread(void *arg) {
    (void)arg;
    if (net_start(&options)) g6_request_stop();
    while (!stopping()) {
        pid_t pid = find_gta();
        if (pid > 0) { g_pid = pid; session(); g_pid = 0; }
        for (int i = 0; i < 5 && !stopping(); i++) usleep(200000);
    }
    g6_report_close();
    return NULL;
}

#ifndef G6_EMBEDDED
int main(void) {
    if (!g6_report_init()) return 1;
    g6_report_thread(NULL);
    return 0;
}
#endif
