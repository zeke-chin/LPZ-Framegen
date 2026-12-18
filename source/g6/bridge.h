// SPDX-License-Identifier: GPL-3.0-only
#pragma once
#include "client.h"
#include <unistd.h>
#ifdef G6_EMBEDDED
void g6_offer(const g6_picture *pic, unsigned id);
int g6_collect(uint64_t *shown);
#else
#include <arpa/inet.h>
#include <sys/socket.h>
#include <sys/time.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <errno.h>
#include <string.h>
#define G6_LOCAL_MAGIC 0x315a504cu
typedef struct { uint32_t magic, pid, id; } g6_hello_local;
static inline struct sockaddr_in g6_local(void) {
    struct sockaddr_in a = {0};
    a.sin_family = AF_INET;
    a.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    a.sin_port = htons(G6_PORT);
    return a;
}
static inline int g6_limits(int fd) {
    struct timeval timeout = {1, 0};
    int yes = 1;
#ifdef SO_NOSIGPIPE
    if (setsockopt(fd, SOL_SOCKET, SO_NOSIGPIPE, &yes, sizeof yes)) return -1;
#endif
    setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &yes, sizeof yes);
    return setsockopt(fd, SOL_SOCKET, SO_RCVTIMEO, &timeout, sizeof timeout) ||
           setsockopt(fd, SOL_SOCKET, SO_SNDTIMEO, &timeout, sizeof timeout);
}
static inline int g6_io(int fd, void *p, size_t bytes, int write_data) {
    while (bytes) {
        ssize_t r = write_data ? send(fd, p, bytes, 0) : recv(fd, p, bytes, 0);
        if (r < 0 && errno == EINTR) continue;
        if (r <= 0) return -1;
        p = (char *)p + r;
        bytes -= r;
    }
    return 0;
}
static inline int g6_body(int fd, g6_picture *p, int hdr, int tx) {
    if (g6_io(fd, &p->h, sizeof p->h, tx) || !g6_valid(&p->h)) return -1;
    return g6_io(fd, p->pixels, p->h.count * OVL_TILE_BYTES, tx) ||
           (hdr && g6_io(fd, p->pixels + G6_CAPACITY * OVL_TILE_TEXELS, p->h.count * OVL_TILE_TEXELS, tx));
}
#endif
