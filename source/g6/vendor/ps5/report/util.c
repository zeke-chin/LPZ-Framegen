/* util.c - see util.h. SPDX-License-Identifier: GPL-3.0-only */
#include "util.h"

#include <pthread.h>
#include <unistd.h>
#include <stdarg.h>
#include <stdio.h>
#include <string.h>
#include <time.h>

typedef struct { char pad[45]; char msg[3075]; } notify_t;
int sceKernelSendNotificationRequest(int, notify_t *, size_t, int);

static FILE *g_log;
static uint64_t g_t0;
static pthread_mutex_t g_log_mx = PTHREAD_MUTEX_INITIALIZER;

uint64_t now_us(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
}

void log_open(const char *path) {
    g_t0 = now_ms();
    g_log = fopen(path, "a");
}

void lg(const char *fmt, ...) {
    char b[1600];
    va_list ap;
    va_start(ap, fmt); vsnprintf(b, sizeof b, fmt, ap); va_end(ap);
    if (!g_log) return;
    uint64_t t = now_ms() - g_t0;
    pthread_mutex_lock(&g_log_mx);
    fprintf(g_log, "[%6llu.%03llu] %s\n", (unsigned long long)(t / 1000), (unsigned long long)(t % 1000), b);
    fflush(g_log);
#ifdef LPZ_G6
    fsync(fileno(g_log));   /* the line must survive a console crash */
#endif
    pthread_mutex_unlock(&g_log_mx);
}

void notify(const char *fmt, ...) {
    notify_t n;
    va_list ap;
    memset(&n, 0, sizeof n);
    strcpy(n.msg, "GTA6 字幕: ");
    va_start(ap, fmt); vsnprintf(n.msg + strlen(n.msg), 1000, fmt, ap); va_end(ap);
    lg("NOTE %s", n.msg);
    sceKernelSendNotificationRequest(0, &n, sizeof n, 0);
}
