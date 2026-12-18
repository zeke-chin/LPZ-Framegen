/* util.h - clock, log file and system notifications for the g6-report payload. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_UTIL_H
#define G6_UTIL_H

#include <stdint.h>

#ifndef G6_ROOT
#define G6_ROOT    "/data/gta6-subs-ps5"
#endif
#define G6_VERSION "0.1.0"

uint64_t now_us(void);
static inline uint64_t now_ms(void) { return now_us() / 1000; }

void log_open(const char *path);
/* file only: klog can block when the kernel log is full, and with it everything that logs (gta6-subprobe lesson) */
void lg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void notify(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

static inline uint32_t u32at(const uint8_t *b, uint32_t o) { uint32_t v; __builtin_memcpy(&v, b + o, 4); return v; }
static inline uint64_t u64at(const uint8_t *b, uint32_t o) { uint64_t v; __builtin_memcpy(&v, b + o, 8); return v; }
static inline uint16_t u16at(const uint8_t *b, uint32_t o) { uint16_t v; __builtin_memcpy(&v, b + o, 2); return v; }

#endif
