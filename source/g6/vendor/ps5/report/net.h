/* net.h - the one TCP connection to the server (G6SP, protocol/PROTOCOL.md). The payload connects, reconnects every
 * 2 s when the link drops, and runs a reader thread for what the server sends. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_NET_H
#define G6_NET_H

#include <stdint.h>
#include "g6sp.h"
#include "layer.h"
#include "game_build.h"

typedef struct {
    char host[128];
    uint16_t port;
    uint32_t caps;           /* G6_CAP_* sent in HELLO */
    int wait_for_display;    /* opt in only with a consumer that reports actual presentation */
} net_opts;

/* what the server asked for (CONFIG); defaults until it says otherwise */
extern volatile g6_config g_cfg;
/* Subtitle white for HDR10 packing, cd/m2 (CONFIG tail, else OVL_PAPER_WHITE). */
unsigned net_hdr_white(void);
extern layer_store g_layer;   /* guarded by net_layer_lock / unlock */

/* reads "a.b.c.d" or "a.b.c.d:port" (IPv4 only, no host names) from the first non-comment line; 0 = ok */
int net_read_server(const char *path, net_opts *o);
int net_start(const net_opts *o);
void net_stop(void);
/* 1 holds the layer lock for publication. 0 retries later, -1 means superseded. */
int net_claim(uint32_t version);
void net_game(enum game_build build);   /* sends a fresh HELLO, also remembered across reconnects */
int net_connected(void);
/* bumps on every new connection, so the reporters can resend DISPLAY */
uint32_t net_generation(void);
/* one frame; dropped (returns -1) when not connected. Thread safe. */
int net_send(uint16_t type, const void *body, uint32_t len, uint64_t t_us);
/* Zero until this connection opts into audio. Never deliver an earlier connection's PCM. */
uint32_t net_audio_generation(void);
int net_send_audio(uint32_t generation, const g6_audio_hdr *h, const void *pcm, uint32_t bytes, uint64_t t_us);
void net_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

void net_layer_lock(void);
void net_layer_unlock(void);
/* Switch the consumer at runtime. Disabling completes a pending commit as STORED. */
void net_wait_for_display(int enabled);
/* Call outside the layer lock. Acknowledge a presented version exactly once, or report a drop with time 0.
 * Late completions after a newer commit or disconnect are ignored (return -1). */
int net_layer_presented(uint32_t version, uint64_t shown_at_us);

typedef struct { uint64_t sent_bytes, recv_bytes, frames_out, frames_in, connects, send_errors; uint32_t rtt_us; } net_stats;
const net_stats *net_get_stats(void);

#endif
