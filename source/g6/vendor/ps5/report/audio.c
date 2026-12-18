/* audio.c - see audio.h. The read loop follows weio147/ps5-gta6-subtitles src/ps5/main.cpp (avcap_thread): drain
 * while data comes, poll on EMPTY, restart the capture after 5 s without data, format detected from the samples.
 * SPDX-License-Identifier: GPL-3.0-only */
#include "audio.h"
#include "avcap2.h"
#include "game.h"
#include "g6sp.h"
#include "net.h"
#include "util.h"

#include <pthread.h>
#include <stdint.h>
#include <stdatomic.h>
#include <stdio.h>
#include <string.h>
#include <unistd.h>

#define RATE      48000u
#define POLL_US   5000u
#define CHUNK     1024u      /* frames per AUDIO message: 21 ms */

static avcap *g_cap;         /* opened once at start, before other threads use the kernel R/W primitives */
static pthread_t g_reader;
static atomic_int g_running;  /* owned by the session thread, cleared before join */
static audio_stats g_as = {.auth_mode = -1, .format = -1};

const audio_stats *audio_get_stats(void) { return &g_as; }

/* 1 = int16 pairs, 0 = float32, -1 = not enough non-zero data yet (the probe's test) */
static int detect_s16(const void *p, int bytes) {
    const uint32_t *w = p;
    int nz = 0, bad = 0;
    for (int k = 0; k < bytes / 4; ++k) {
        uint32_t e = (w[k] >> 23) & 0xFF;
        if (!w[k] || w[k] == 0x80000000u) continue;
        ++nz;
        if (e == 0xFF || e > 0x7F || e < 0x50) ++bad;
    }
    if (nz < 64) return -1;
    return bad * 4 > nz ? 1 : 0;
}

static int16_t to_s16(float x) {
    float v = x * 32767.f;
    if (v > 32767.f) return 32767;
    if (v < -32768.f) return -32768;
    return (int16_t)(v >= 0 ? v + 0.5f : v - 0.5f);
}

static void capture(avcap *cap, pid_t pid, uint32_t generation) {
    static float buf[0x2000 / sizeof(float)];      /* one ReadAudio: 1024 stereo float frames */
    static int16_t out[CHUNK * 2];
    unsigned char meta[AVCAP2_META_SIZE];
    uint64_t index = 0, last_data = now_us(), last_restart = last_data;
    while (g_running && game_active(pid) && net_audio_generation() == generation) {
        int got = avcap_read(cap, buf, sizeof buf, meta, 1);
        if (!g_running || !game_active(pid) || net_audio_generation() != generation) break;
        uint64_t now = now_us();
        if (got > 0) {
            int n = got > (int)sizeof buf ? (int)sizeof buf : got;
            uint32_t frames;
            last_data = now;
            g_as.reads++;
            if (g_as.format < 0) {                    /* keep trying: the console may start silent */
                g_as.format = detect_s16(buf, n);
                if (g_as.format < 0) continue;        /* silence or undecided: nothing worth sending */
                lg("audio: %s stereo, %d bytes per read", g_as.format ? "int16" : "float32", n);
            }
            /* one read can hold more than CHUNK frames (int16: up to 2048): send it in CHUNK-frame pieces */
            uint32_t total = (uint32_t)n / (g_as.format == 1 ? 4u : 8u);
            for (uint32_t off = 0; off < total; off += frames) {
                frames = total - off < CHUNK ? total - off : CHUNK;
                if (g_as.format == 1) memcpy(out, (const int16_t *)(const void *)buf + off * 2, frames * 4);
                else for (uint32_t i = 0; i < frames * 2; i++) out[i] = to_s16(buf[off * 2 + i]);
                g_as.frames += frames;
                if (g_running && game_active(pid)) {
                    g6_audio_hdr h = {RATE, 2, G6_PCM_S16, (uint16_t)frames, index};
                    /* t_us: when the first frame of this piece was (about) captured */
                    uint64_t t0 = now - (uint64_t)(total - off) * 1000000u / RATE;
                    if (!net_send_audio(generation, &h, out, frames * 4, t0)) g_as.sent_frames += frames;
                }
                index += frames;
            }
            continue;                                 /* drain: more may be waiting */
        }
        unsigned u = (unsigned)got;
        if (u == AVCAP2_EMPTY) {
            g_as.empty++;
            if (now - last_data > 5000000 && now - last_restart > 15000000) {
                lg("audio: no data for %.0f s, restarting capture", (double)(now - last_data) / 1e6);
                if (avcap_restart(cap)) break;
                g_as.format = -1;
                g_as.restarts++;
                last_restart = now_us();
            } else {
                usleep(POLL_US);
            }
        } else if (u == AVCAP2_OVERRUN) {
            g_as.overruns++;
        } else {
            if (++g_as.errors <= 10) lg("audio: ReadAudio rv=%#x", u);
            if ((u == AVCAP2_ENDED || now - last_data > 2000000) && now - last_restart > 3000000) {
                if (avcap_restart(cap)) break;
                g_as.format = -1;
                g_as.restarts++;
                last_restart = now_us();
            } else {
                usleep(20000);
            }
        }
    }
}

static void *audio_thread(void *arg) {
    pid_t pid = (pid_t)(intptr_t)arg;
    while (g_running && game_active(pid)) {
        uint32_t generation = net_audio_generation();
        if (!generation) { usleep(50000); continue; }
        g_as.format = -1;
        capture(g_cap, pid, generation);
    }
    return NULL;
}

/* Opening the device resolves libkernel and loads modules through the SDK's kernel R/W, which is not thread safe:
 * it must run in main() before the network, launch watcher and game session threads start. The device then stays
 * open; between sessions nobody reads it and nothing is sent. */
int audio_init(void) {
    avcap_status st;
    g_cap = avcap_open(&st);
    g_as.auth_mode = st.auth_mode;
    snprintf(g_as.stage, sizeof g_as.stage, "%s", st.stage);
    if (!g_cap) {
        lg("audio: capture not available: %s (rv %#x)", st.stage, st.rv);
        return -1;
    }
    lg("audio: capture open, auth mode %d", st.auth_mode);
    g_as.open = 1;
    return 0;
}

int audio_start(pid_t pid) {
    if (!g_cap || g_running || !game_active(pid)) return -1;
    g_running = 1;
    if (pthread_create(&g_reader, NULL, audio_thread, (void *)(intptr_t)pid)) {
        g_running = 0;
        return -1;
    }
    return 0;
}

void audio_close(void) {
    if (g_running) audio_stop();
    if (g_cap) { avcap_close(g_cap); g_cap = NULL; }
    g_as.open = 0;
}

void audio_stop(void) {
    if (!g_running) return;
    g_running = 0;
    pthread_join(g_reader, NULL);
}
