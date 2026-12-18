/* radio.h - the radio object, read into a G6SP RADIO message (IDs and positions only; the server looks them up).
 * SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_RADIO_H
#define G6_RADIO_H

#include <stdint.h>
#include "g6sp.h"

#define RADIO_ITEMS_MAX 16

typedef struct {
    g6_radio_hdr h;
    g6_radio_item it[RADIO_ITEMS_MAX];
} radio_msg;

/* 0 = the radio object is there (call after g_base is known; waits are the caller's) */
int radio_init(void);
/* one snapshot; nearby = also the stations heard around the player (voiced array, refreshed once a second).
 * Returns the message size in bytes. */
uint32_t radio_read(radio_msg *m, int nearby);

#endif
