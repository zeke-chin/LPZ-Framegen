/* LPZ adaptation of gta6-subs-ps5 f3a7e4a. No game patches or loader.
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
#include <pthread.h>
#include <stdio.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <unistd.h>

#define LOCK_PORT   47993           /* bound on 127.0.0.1 while running: a second copy exits */
#define SERVER_TXT  G6_ROOT "/server.txt"

static int single_instance(void) {
    int fd = socket(AF_INET, SOCK_STREAM, 0), one = 1;
    struct sockaddr_in a;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(LOCK_PORT);
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof one);
    return fd >= 0 && !bind(fd, (struct sockaddr *)&a, sizeof a) && !listen(fd, 1) ? 0 : -1;
}

static int alive(void) { return game_active(g_pid); }

static void send_display(const g6_display *d) {
    net_send(G6_DISPLAY, d, sizeof *d, 0);
    lg("display %ux%u %s%s max_tiles=%u", d->width, d->height, d->hdr ? "HDR" : "SDR",
       d->flags ? " (guessed)" : "", d->max_tiles);
}

static void memory_session(void) {
    static radio_msg rm;
    static waves_msg wm;
    uint64_t t_radio = 0, t_waves = 0, t_vm = 0, t_alive = 0, t_disp = 0, t_stat = 0;
    uint32_t gen = 0;
    int have_waves = 0, have_radio = 0, reporting = 0;
    uint64_t t_init = 0;
    g6_display display = {0};

    for (;;) {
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
            if (audio_start(g_pid)) net_log("audio: cannot start capture thread");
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
                g6_display next = {3840, 2160, hdr, 7, capacity, 0};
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
        usleep(10000);
    }
    overlay_stop();
    if (display.max_tiles && net_connected()) {
        display.max_tiles = 0;
        send_display(&display);
    }
}

static void session(void) {
    uint64_t start = now_ms();
    enum game_build build;
    do {
        if (!alive()) return;
        g_base = eboot_base(g_pid);
        build = game_verify(g_pid, g_base);
        if (build != GAME_UNKNOWN) break;
        usleep(100000);
    } while (now_ms() - start < 5000);

    if (build == GAME_VERIFIED) {
        memory_session();
    } else {
        net_game(build);
        if (audio_start(g_pid)) net_log("audio: cannot start capture thread");
        net_log("game pid %d: %s, audio only", (int)g_pid,
                build == GAME_UNKNOWN ? "cannot read build signatures" : "base or build signatures do not match");
        while (alive()) usleep(100000);
    }
    audio_stop();
    net_game(GAME_IDLE);
    g_base = 0;
    net_log("game closed");
}

#ifdef G6_EMBEDDED
static int run_report(void) {
#else
int main(void) {
#endif
    net_opts o;
    if (single_instance()) {
        notify("已经在运行了");
        return 0;
    }
    mkdir(G6_ROOT, 0777);
    log_open(G6_ROOT "/report.log");
    lg("g6-report " G6_VERSION " pid %d", (int)getpid());
#ifndef G6_EMBEDDED
    FILE *pf = fopen(G6_ROOT "/report-pid.txt", "w");   /* the loader names every payload payload.elf: tools/ps5.sh stops this pid */
    if (pf) { fprintf(pf, "%d\n", (int)getpid()); fclose(pf); }
#endif
    if (net_read_server(SERVER_TXT, &o)) {
        notify("请在 %s 写上服务端地址（例如 192.168.1.10 或 192.168.1.10:%d）", SERVER_TXT, G6SP_PORT);
        return 1;
    }
    o.caps = G6_CAP_RADIO | G6_CAP_WAVES | G6_CAP_LAYER | G6_CAP_AUDIO;
    net_start(&o);
    lg("v" G6_VERSION " 已启动，服务端 %s:%u", o.host, o.port);
    for (;;) {
        pid_t pid = find_gta();
        if (pid > 0) { g_pid = pid; session(); g_pid = 0; }
        sleep(1);
    }
    return 0;
}

#ifdef G6_EMBEDDED
void *g6_report_thread(void *arg) {
    (void)arg;
    run_report();
    return NULL;
}
#endif
