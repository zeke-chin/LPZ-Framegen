/* g6-report side of the G6OV subtitle exchange. SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_OVERLAY_H
#define G6_OVERLAY_H

#include <stdint.h>

/* Single caller, the game session. Poll even when offline to clear the last picture.
 * Returns zero in store-only mode, otherwise the actual capacity and active format. */
uint16_t overlay_poll(uint64_t now_ms, uint8_t *hdr);
uint32_t overlay_display_flags(void);
int overlay_staged(void);
void overlay_stop(void);

#endif
