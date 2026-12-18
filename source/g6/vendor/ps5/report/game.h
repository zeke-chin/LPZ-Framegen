/* game.h - find GTA VI and read its memory (read only). SPDX-License-Identifier: GPL-3.0-only */
#ifndef G6_GAME_H
#define G6_GAME_H

#include <stddef.h>
#include <stdint.h>
#include <sys/types.h>

#include "game_build.h"

#define GTA_TITLE   GTAVI_TITLE_ID
#define GTA_VERSION "01.002.001"   /* every address below is for this build only */

extern pid_t g_pid;
extern uint64_t g_base;            /* eboot.bin base, 0x400000 so far */

pid_t find_gta(void);
int game_active(pid_t pid);
enum game_build game_verify(pid_t pid, uint64_t base);
uint64_t eboot_base(pid_t pid);

/* plain read: eboot image and anything already validated */
int rd(uint64_t a, void *v, size_t n);
uint64_t rq(uint64_t a);
uint32_t rdw(uint64_t a);

/* Reads of objects found by following pointers go through the game's own memory map, and the address is written to
 * lastread.txt first. rd_safe: rw regions at 0x10_0000_0000 and up (the game heap; what gta6-subprobe ran with).
 * rd_mapped: any rw region at or above the eboot base (also the eboot's data; the RAGE wave and bank pools). A sweep over all stations
 * once hung the kernel read, and with it the console (gta6-subprobe). */
void vm_refresh(void);
int vm_regions(void);
int vm_contains_rw(uint64_t address, size_t size);
int rd_safe(uint64_t a, void *v, size_t n);
int rd_mapped(uint64_t a, void *v, size_t n);
int plausible_ptr(uint64_t p);

/* output mode from the game's display configuration (eboot +0x0E7BBA80, from gtavi-ps5-native-subs Phase 2C) */
int game_display(uint16_t *w, uint16_t *h, uint8_t *hdr);

#endif
