/* net.c - see net.h. SPDX-License-Identifier: GPL-3.0-only */
#include "net.h"
#include "game.h"
#include "util.h"

#include <arpa/inet.h>
#include <errno.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <pthread.h>
#include <stdarg.h>
#include <stdatomic.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <unistd.h>

volatile g6_config g_cfg = {1, 1, 1, 0, 100, 250, 0};
static volatile uint16_t g_hdr_white;   /* CONFIG tail; 0 = built-in white */
unsigned net_hdr_white(void) { return g_hdr_white ? g_hdr_white : 203u; }   /* OVL_PAPER_WHITE */
layer_store g_layer;

static net_opts g_opts;
static enum game_build g_build;  /* guarded by g_tx */
static int g_fd = -1;
static atomic_int g_up, closing;
static pthread_t reader;
static int running;
static atomic_uint g_gen;
static uint32_t g_seq;
static net_stats g_ns;
static pthread_mutex_t g_tx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t g_lmx = PTHREAD_MUTEX_INITIALIZER;
/* One completed future delta can wait for the current SHOWN. It already
 * owns references to its unchanged tiles and never overwrites the GPU front. */
static layer_store g_queue;
static int g_pending;   /* protected by g_lmx, refers exclusively to g_layer.front */

const net_stats *net_get_stats(void) { return &g_ns; }
int net_connected(void) { return g_up; }
uint32_t net_generation(void) { return g_gen; }
void net_layer_lock(void) { pthread_mutex_lock(&g_lmx); }
void net_layer_unlock(void) { pthread_mutex_unlock(&g_lmx); }

/* dotted IPv4 only: no resolver, so the payload imports nothing from libSceNet's DNS side */
static int parse_ipv4(const char *s, uint32_t *out) {
    uint32_t v = 0;
    for (int i = 0; i < 4; i++) {
        uint32_t part = 0;
        int digits = 0;
        while (*s >= '0' && *s <= '9' && digits < 4) { part = part * 10 + (uint32_t)(*s++ - '0'); digits++; }
        if (!digits || part > 255) return -1;
        v = v << 8 | part;
        if (i < 3 && *s++ != '.') return -1;
    }
    if (*s) return -1;
    *out = htonl(v);
    return 0;
}

int net_read_server(const char *path, net_opts *o) {
    char line[256];
    FILE *f = fopen(path, "r");
    o->port = G6SP_PORT;
    o->wait_for_display = 0;
    o->host[0] = 0;
    if (!f) return -1;
    while (fgets(line, sizeof line, f)) {
        char *p = line, *e;
        while (*p == ' ' || *p == '\t') p++;
        if (*p == '#' || *p == '\r' || *p == '\n' || !*p) continue;
        p[strcspn(p, " \t\r\n#")] = 0;
        if ((e = strchr(p, ':'))) { *e++ = 0; o->port = (uint16_t)atoi(e); }
        snprintf(o->host, sizeof o->host, "%.*s", (int)sizeof o->host - 1, p);   /* too long: parse_ipv4 rejects it */
        break;
    }
    fclose(f);
    uint32_t ip;
    return o->host[0] && o->port && !parse_ipv4(o->host, &ip) ? 0 : -1;
}

static int send_all(int fd, const void *b, size_t n) {
    const uint8_t *p = b;
    while (n) {
        ssize_t w = send(fd, p, n, 0);
        if (w < 0 && errno == EINTR) continue;
        if (w <= 0) return -1;
        p += w; n -= (size_t)w;
    }
    return 0;
}

static int recv_all(int fd, void *b, size_t n) {
    uint8_t *p = b;
    int pinged = 0;
    while (n) {
        ssize_t r = recv(fd, p, n, 0);
        if (r < 0 && errno == EINTR) continue;
        /* A healthy connection can be quiet for the whole duration of a subtitle. Probe once before expiring it. */
        if (r < 0 && (errno == EAGAIN || errno == EWOULDBLOCK) && !pinged) {
            g6_ping ping = {now_us(), 0};
            if (net_send(G6_PING, &ping, sizeof ping, 0)) return -1;
            pinged = 1;
            continue;
        }
        if (r <= 0) return -1;
        pinged = 0;
        p += r; n -= (size_t)r;
    }
    return 0;
}

static void drop(void) {
    if (g_fd >= 0) shutdown(g_fd, SHUT_RDWR);
    g_up = 0;
}

static int send_locked(uint16_t type, const void *a, uint32_t alen, const void *b, uint32_t blen, uint64_t t_us,
                      uint32_t generation) {
    g6_frame f;
    int rc = -1;
    if (g_up && g_fd >= 0 && (!generation || generation == g_gen)) {
        g6_frame_init(&f, type, alen + blen, ++g_seq, t_us ? t_us : now_us());
        if (!send_all(g_fd, &f, sizeof f) && (!alen || !send_all(g_fd, a, alen)) && (!blen || !send_all(g_fd, b, blen))) {
            rc = 0;
            g_ns.frames_out++;
            g_ns.sent_bytes += sizeof f + alen + blen;
        } else {
            g_ns.send_errors++;
            drop();
        }
    }
    return rc;
}

static int send_frame(uint16_t type, const void *a, uint32_t alen, const void *b, uint32_t blen, uint64_t t_us,
                      uint32_t generation) {
    pthread_mutex_lock(&g_tx);
    int rc = send_locked(type, a, alen, b, blen, t_us, generation);
    pthread_mutex_unlock(&g_tx);
    return rc;
}

int net_send(uint16_t type, const void *body, uint32_t len, uint64_t t_us) {
    return send_frame(type, body, len, NULL, 0, t_us, 0);
}

static uint32_t audio_generation_locked(void) {
    return g_up && g_build != GAME_IDLE && g_cfg.audio ? g_gen : 0;
}

uint32_t net_audio_generation(void) {
    pthread_mutex_lock(&g_tx);
    uint32_t gen = audio_generation_locked();
    pthread_mutex_unlock(&g_tx);
    return gen;
}

int net_send_audio(uint32_t generation, const g6_audio_hdr *h, const void *pcm, uint32_t bytes, uint64_t t_us) {
    int rc = -1;
    pthread_mutex_lock(&g_tx);
    if (generation && generation == audio_generation_locked())
        rc = send_locked(G6_AUDIO, h, sizeof *h, pcm, bytes, t_us, generation);
    pthread_mutex_unlock(&g_tx);
    return rc;
}

/* Called with g_lmx held. Keep a partially received replacement intact. */
static void advance_layer(void) {
    g_pending = !!g_queue.front.tile;
    if (!g_pending) return;
    layer_pic old = g_layer.front;
    g_layer.front = g_queue.front;
    g_queue.front = old;
    layer_free(&g_queue);
    g_layer.version++;
}

int net_layer_presented(uint32_t version, uint64_t shown_at_us) {
    net_layer_lock();
    if (!g_pending || version != g_layer.version) {
        net_layer_unlock();
        return -1;
    }
    g6_layer_ack ack = {g_layer.front.set_id, shown_at_us ? G6_ACK_SHOWN : G6_ACK_DROPPED, shown_at_us};
    advance_layer();
    uint32_t generation = g_gen;
    net_layer_unlock();
    return send_frame(G6_LAYER_ACK, &ack, sizeof ack, NULL, 0, 0, generation);
}

void net_wait_for_display(int enabled) {
    net_layer_lock();
    g_opts.wait_for_display = enabled;
    int stored = !enabled && g_pending;
    g6_layer_ack ack = {g_layer.front.set_id, G6_ACK_STORED, 0};
    uint32_t generation = g_gen;
    int queued = stored && g_queue.front.tile;
    g6_layer_ack next = {g_queue.front.set_id, G6_ACK_STORED, 0};
    if (stored) {
        advance_layer();
        g_pending = 0;
    }
    net_layer_unlock();
    if (stored) send_frame(G6_LAYER_ACK, &ack, sizeof ack, NULL, 0, 0, generation);
    if (queued) send_frame(G6_LAYER_ACK, &next, sizeof next, NULL, 0, 0, generation);
}

void net_log(const char *fmt, ...) {
    char b[1024];
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(b, sizeof b, fmt, ap);
    va_end(ap);
    if (n < 0) return;
    if (n >= (int)sizeof b) n = sizeof b - 1;
    lg("%s", b);
    net_send(G6_LOG, b, (uint32_t)n, 0);
}

static int dial(void) {
    struct sockaddr_in a;
    struct timeval tv = {5, 0};
    int one = 1, fd;
    memset(&a, 0, sizeof a);
    a.sin_family = AF_INET;
    a.sin_port = htons(g_opts.port);
    if (parse_ipv4(g_opts.host, &a.sin_addr.s_addr)) return -1;
    if ((fd = socket(AF_INET, SOCK_STREAM, 0)) < 0) return -1;
    setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &tv, sizeof tv);
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof one);
    setsockopt(fd, SOL_SOCKET, SO_KEEPALIVE, &one, sizeof one);
    /* a send after the server went away must fail with EPIPE, not raise SIGPIPE (which ends the payload) */
#ifdef SO_NOSIGPIPE   /* PS5 and macOS; a Linux host build (tests/c/report_host.c) ignores SIGPIPE instead */
    setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &one, sizeof one);
#endif
    if (connect(fd, (struct sockaddr *)&a, sizeof a)) { close(fd); return -1; }
    struct timeval idle = {0, 750000};
    setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &idle, sizeof idle);
    return fd;
}

static void on_frame(const g6_frame *f, const uint8_t *body) {
    switch (f->type) {
    case G6_HELLO:
        if (f->length >= sizeof(g6_hello)) {
            g6_hello h;
            memcpy(&h, body, sizeof h);
            h.build[sizeof h.build - 1] = 0;
            lg("server: %s caps %#x", h.build, h.caps);
        }
        break;
    case G6_CONFIG:
        if (f->length >= sizeof(g6_config)) {
            g6_config c;
            memcpy(&c, body, sizeof c);
            if (c.radio_period_ms < 20) c.radio_period_ms = 20;
            if (c.waves_period_ms < 50) c.waves_period_ms = 50;
            pthread_mutex_lock(&g_tx);
            g_cfg = c;
            pthread_mutex_unlock(&g_tx);
            if (f->length >= sizeof c + sizeof(g6_config_ext)) {
                g6_config_ext e;
                memcpy(&e, body + sizeof c, sizeof e);
                if (e.hdr_white_nits != g_hdr_white) lg("config: HDR subtitle white %u nits", e.hdr_white_nits);
                g_hdr_white = e.hdr_white_nits;
            }
            lg("config: radio %u/%u ms nearby %u waves %u/%u ms audio %u", c.radio, c.radio_period_ms, c.nearby,
               c.waves, c.waves_period_ms, c.audio);
        }
        break;
    case G6_PING:
        if (f->length >= sizeof(g6_ping)) {
            g6_ping p;
            memcpy(&p, body, sizeof p);
            p.t1 = now_us();
            net_send(G6_PONG, &p, sizeof p, 0);
        }
        break;
    case G6_PONG:
        if (f->length >= sizeof(g6_ping)) {
            g6_ping p;
            memcpy(&p, body, sizeof p);
            uint64_t t = now_us();
            if (p.t0 && t > p.t0) g_ns.rtt_us = (uint32_t)(t - p.t0);
        }
        break;
    case G6_LAYER_BEGIN:
        net_layer_lock();
        layer_begin(&g_layer, body, f->length);
        /* A third set may only preempt both pictures with a full reset. */
        if (g_queue.front.tile && f->length >= sizeof(g6_layer_begin) &&
            !body[offsetof(g6_layer_begin, full)]) g_layer.bad = 1;
        net_layer_unlock();
        break;
    case G6_TILES:
        net_layer_lock(); layer_tiles(&g_layer, body, f->length); net_layer_unlock();
        break;
    case G6_LAYER_COMMIT: {
        g6_layer_ack ack;
        g6_layer_commit c = {0};
        if (f->length >= sizeof c) memcpy(&c, body, sizeof c);
        uint64_t now = now_us();
        int far = c.present_at_us > now && c.present_at_us - now > 2000000u;
        if (far) lg("layer %u dropped: present_at_us more than 2 s ahead", c.set_id);
        net_layer_lock();
        /* A standalone parameter update cannot displace an already queued picture. */
        if (far || (!g_layer.receiving && g_queue.front.tile)) g_layer.bad = 1;
        g6_layer_ack old = {g_layer.front.set_id, G6_ACK_DROPPED, 0};
        g6_layer_ack extra = {g_queue.front.set_id, G6_ACK_DROPPED, 0};
        int queue = c.present_at_us && g_pending;
        int superseded = 0, discard = 0, defer;
        if (queue) {
            if (g_queue.front.tile) g_layer.bad = 1;
            /* Validate the received back picture without releasing front. */
            g_queue.back = g_layer.back;
            memset(&g_layer.back, 0, sizeof g_layer.back);
            g_queue.receiving = g_layer.receiving;
            g_queue.bad = g_layer.bad;
            g_queue.got = g_layer.got;
            g_layer.receiving = g_layer.bad = 0;
            defer = !layer_commit_from(&g_queue, &g_layer.front, body, f->length, &ack);
            if (defer) g_layer.sets++;
            else g_layer.dropped++;
        } else {
            defer = !layer_commit(&g_layer, body, f->length, &ack) && g_opts.wait_for_display;
            if (defer) {
                superseded = g_pending;
                discard = !!g_queue.front.tile;
                layer_free(&g_queue);
                g_pending = 1;
            }
        }
        net_layer_unlock();
        if (superseded) net_send(G6_LAYER_ACK, &old, sizeof old, 0);
        if (discard) net_send(G6_LAYER_ACK, &extra, sizeof extra, 0);
        if (!defer) net_send(G6_LAYER_ACK, &ack, sizeof ack, 0);
        break;
    }
    default:
        break;   /* unknown types are skipped */
    }
}

static void hello_locked(void) {
    g6_hello h;
    memset(&h, 0, sizeof h);
    h.role = G6_ROLE_PS5;
    if (g_build != GAME_IDLE) {
        snprintf(h.title, sizeof h.title, "%s", GTA_TITLE);
        h.caps = g_opts.caps & G6_CAP_AUDIO;
        if (g_build == GAME_VERIFIED) h.caps = g_opts.caps | G6_CAP_VERIFIED;
        snprintf(h.game_version, sizeof h.game_version, "%s", g_build == GAME_VERIFIED ? GTA_VERSION :
                 g_build == GAME_UNSUPPORTED ? "unsupported" : "unknown");
    }
    snprintf(h.build, sizeof h.build, "g6-report " G6_VERSION);
    send_locked(G6_HELLO, &h, sizeof h, NULL, 0, 0, 0);
}

void net_game(enum game_build build) {
    net_layer_lock();
    g_pending = 0;
    layer_free(&g_layer);
    layer_free(&g_queue);
    net_layer_unlock();
    pthread_mutex_lock(&g_tx);
    g_build = build;
    if (g_up) hello_locked();
    pthread_mutex_unlock(&g_tx);
}

int net_claim(uint32_t version) {
    if (pthread_mutex_trylock(&g_lmx)) return 0;
    if (version == g_layer.version) return 1;
    net_layer_unlock();
    return -1;
}

static void retry_delay(void) {
    for (int i = 0; i < 20 && !closing; ++i) usleep(100000);
}

static void *net_thread(void *arg) {
    static uint8_t body[G6SP_MAX_PAYLOAD];
    int quiet = 0;
    (void)arg;
    while (!closing) {
        int fd = dial();
        if (fd < 0) {
            if (!quiet++) lg("server %s:%u not reachable, retrying every 2 s", g_opts.host, g_opts.port);
            retry_delay();
            continue;
        }
        pthread_mutex_lock(&g_tx);
        if (closing) { close(fd); pthread_mutex_unlock(&g_tx); break; }
        if (!++g_gen) g_gen = 1;
        g_cfg.audio = 0;
        g_fd = fd; g_up = 1; g_seq = 0;
        hello_locked();
        pthread_mutex_unlock(&g_tx);
        g_ns.connects++;
        quiet = 0;
        lg("connected to %s:%u", g_opts.host, g_opts.port);
        for (;;) {
            g6_frame f;
            if (recv_all(fd, &f, sizeof f) || g6_frame_check(&f)) break;
            if (recv_all(fd, body, f.length)) break;
            g_ns.frames_in++;
            g_ns.recv_bytes += sizeof f + f.length;
            on_frame(&f, body);
        }
        net_layer_lock();
        g_pending = 0;
        layer_free(&g_layer);
        layer_free(&g_queue);
        net_layer_unlock();
        pthread_mutex_lock(&g_tx);
        g_up = 0; g_fd = -1;
        close(fd);
        pthread_mutex_unlock(&g_tx);
        lg("disconnected");
        retry_delay();
    }
    return NULL;
}

int net_start(const net_opts *o) {
    g_opts = *o;
    layer_init(&g_layer);
    closing = 0;
    if (pthread_create(&reader, NULL, net_thread, NULL)) return -1;
    running = 1;
    return 0;
}

void net_stop(void) {
    if (!running) return;
    closing = 1;
    pthread_mutex_lock(&g_tx);
    drop();
    pthread_mutex_unlock(&g_tx);
    pthread_join(reader, NULL);
    running = 0;
}
