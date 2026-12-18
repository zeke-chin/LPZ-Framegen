/* log.h - shim: the HearBridge sources log through log_line(); here that is the payload's file log (report/util.c).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef HEARBRIDGE_LOG_SHIM_H
#define HEARBRIDGE_LOG_SHIM_H
void lg(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
#define log_line lg
#endif
