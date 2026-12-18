/* gtavi_handoff.h - the contract between the loader payload (gtavi_subs_loader.c), the transient in-game loader stub
 * (gtavi_threadblob.c) and the in-game module (gtavi_subs_mod.cpp).
 *
 * Game addresses (eboot.bin RVAs, PPSA38500 01.002.001):
 *   GTAVI_MAILBOX_RVA   0x0E7C5B00..0x0E7C5BFF  256-byte status mailbox. Owned by the module except for pub_check and
 *                                               pub (g6-report); read by the loaders.
 *   GTAVI_HANDOFF_RVA   0x0E7C5C00..            struct gtavi_handoff (transient). Written by the loader after a verify-zero
 *                                               check, read by the stub and the module, zeroed by the loader after use.
 *   GTAVI_SLOT_END_RVA  0x0E7C5FF0              end of the verified-zero .bss gap used above (PS5_OFFSETS.md Phase 2C).
 * ps5-mvexport's alloc_shared (0x0E7C7000) and ps5-mvfg's reg_shared (0x0E7C6000) are not touched.
 *
 * Sequence:
 *   1. The loader verifies the game (title, base, build signatures, code anchors), finds a free .text padding place for
 *      the stub with cave_layout.h rules (verified zero), writes the handoff and the stub, and points the SetFlip GOT at
 *      the stub's one-shot hook (offset 0), which stores nothing but forwards every call to orig_setflip.
 *   2. On the game's flip thread the hook allocates the module region, the CPU heap and the GPU block (direct memory;
 *      the GPU block tries gpu_try[] in order, memory type gpu_type then gpu_type_alt), then creates the stub thread.
 *   3. The stub thread reads the relocated module image from image_path into the module region, reports its FNV-1a,
 *      waits for blob_ready (the loader made the region executable), runs init_array and calls
 *      module_start(handoff). module_start copies what it needs and returns 0 at once; its own threads do the rest.
 *   4. The loader restores the GOT to orig_setflip (only while it still points at the stub), stops the stub thread
 *      (run = 0), waits until neither stub path can be executing, then zeroes the stub bytes and this struct.
 *   5. The module installs its chained SetFlip hook (docs/RENDER_ARCH.md C1-C7) once the GOT holds a value outside the
 *      eboot, i.e. after step 4 restored it.
 *
 * Layout rule: append only. Every field is 8 bytes; the struct must end before GTAVI_SLOT_END_RVA.
 *
 * SPDX-License-Identifier: GPL-3.0-or-later
 */
#ifndef GTAVI_HANDOFF_H
#define GTAVI_HANDOFF_H

#include <stdint.h>

#define GTAVI_TITLE_ID "PPSA38500"
#define GTAVI_EBOOT_BASE 0x400000u
#define GTAVI_EBOOT_END_RVA 0x0E7C8000u

#define GTAVI_MAILBOX_RVA 0x0E7C5B00u
#define GTAVI_MAILBOX_BYTES 0x100u
#define GTAVI_HANDOFF_RVA 0x0E7C5C00u
#define GTAVI_SLOT_END_RVA 0x0E7C5FF0u

#define GTAVI_HANDOFF_MAGIC UINT64_C(0x3146464F48364736)  /* "6G6HOFF1" */
#define GTAVI_HANDOFF_VERSION 1u
#define GTAVI_HANDOFF_PLACEHOLDER UINT64_C(0x5a5a3647485a5a5a) /* patched into the stub: the handoff address */
#define GTAVI_STUB_THREAD_OFF 0x90u /* the stub thread entry, from the stub start */

/* verified RVAs and layout (gtavi_handoff.rva_*) */
#define GTAVI_RVA_SETFLIP_STUB 0x08F69210u
#define GTAVI_RVA_SETFLIP_GOT 0x0A3EB6C0u
#define GTAVI_RVA_SIG1 0x03F72D29u
#define GTAVI_RVA_SIG2 0x03F73F11u
#define GTAVI_RVA_WAVE_POOL 0x0DD33F80u
#define GTAVI_RVA_ACTIVE_MASK 0x0DD2CBB0u
#define GTAVI_RVA_CURSORS 0x0DD2EF58u
#define GTAVI_RVA_BANK_POOL 0x0DD79E00u
#define GTAVI_RVA_MIXER 0x0E7BB860u
#define GTAVI_RVA_ROUTES 0x0DD0A530u
#define GTAVI_RVA_SWAPCHAIN 0x0E3BEE20u
#define GTAVI_RVA_DISPLAY_CFG 0x0E7BBA80u
#define GTAVI_RVA_FLIP_INDEX 0x0E7BB968u

/* gtavi_handoff.verified: what the loader checked in executable bytes the module cannot read (eboot .text is
 * execute-only to the game process) */
#define GTAVI_V_IDENTITY 0x01u /* title PPSA38500, eboot base 0x400000 */
#define GTAVI_V_BUILD 0x02u    /* both build signatures at GTAVI_RVA_SIG1 / SIG2 */
#define GTAVI_V_WAVES 0x04u    /* the wave-pool / mask / cursor / bank cross-references (probe resolve()) */
#define GTAVI_V_MIXER 0x08u    /* the mixer anchors and checks (probe mixer_layout()) */
#define GTAVI_V_SETFLIP 0x10u  /* the SetFlip stub's jmp resolves to the GOT slot */

/* gtavi_handoff.flags */
#define GTAVI_H_AUTO 0x01u /* started by gtavi-subs-auto at a fresh launch */

#define GTAVI_GPU_TRIES 3
/* The GPU block: a control area (shader code, fences, labels, blend job tables), then two tile-layer sets of n tiles each
 * (left + right zone; 64 KiB colour + 16 KiB alpha a tile, plus each layer's position table and alignment slack). The
 * loader asks for n = 110, 72, 48 in that order (docs/RENDER_ARCH.md section 11); the module splits what it receives. */
#define GTAVI_GPU_CTRL_BYTES 0x40000u
#define G6OV_GPU_JOBS_OFF 0x5000u
#define G6OV_GPU_JOBS_STRIDE 0x2000u
#define GTAVI_GPU_SET_BYTES(n) ((uint64_t)(n) * 0x14000u + 0x1000u)
#define GTAVI_GPU_BYTES(n) ((GTAVI_GPU_CTRL_BYTES + 2u * GTAVI_GPU_SET_BYTES(n) + 0xFFFFu) & ~(uint64_t)0xFFFFu)
/* gta6-subs-ps5: far smaller than gtavi-subs (110 / 72 / 48 tiles, 16 MiB heap). Without help the game leaves only
 * about 10 MB of direct memory free at its first flip and needs all of it (even 4 MB made it crash while loading), so
 * g6-report lowers the game's main pool by 32 MiB at launch (ps5/report/poolcut.c) and only then loads the overlay.
 * 48 tiles is about 8 MB (a two-row subtitle band at 4K is 30 x 2 tiles); the module needs little CPU memory. */
#define GTAVI_GPU_TILES_0 48u
#define GTAVI_GPU_TILES_1 32u
#define GTAVI_GPU_TILES_2 16u
#define GTAVI_HEAP_BYTES (2u * 1024u * 1024u) /* the module's CPU heap */
#define GTAVI_GPU_TYPE 0u      /* ps5vk's device-memory type in this game (ps5vk_private.h:111-115) */
#define GTAVI_GPU_TYPE_ALT 12u /* tried when type 0 is refused (ps5-mvexport's marker page type) */

struct gtavi_handoff
{
    uint64_t magic;   /* GTAVI_HANDOFF_MAGIC */
    uint64_t version; /* GTAVI_HANDOFF_VERSION */
    uint64_t size;    /* sizeof(struct gtavi_handoff) */
    uint64_t base;    /* eboot base */
    uint64_t got;     /* base + GTAVI_RVA_SETFLIP_GOT */
    uint64_t orig_setflip; /* the GOT value the stub's hook forwards to (the chain's next) */
    uint64_t stub;    /* the stub's address (the one-shot hook) */
    uint64_t verified; /* GTAVI_V_* */
    uint64_t flags;    /* GTAVI_H_* */
    uint64_t dms;      /* sceKernelGetDirectMemorySize as the loader measured it */
    /* game-process functions the stub calls (resolved by the loader) */
    uint64_t fn_create;       /* scePthreadCreate */
    uint64_t fn_usleep;       /* sceKernelUsleep */
    uint64_t fn_open, fn_read, fn_close;
    uint64_t fn_alloc_direct; /* sceKernelAllocateDirectMemory */
    uint64_t fn_map_direct;   /* sceKernelMapDirectMemory */
    uint64_t fn_avail_direct; /* sceKernelAvailableDirectMemorySize */
    /* the module image */
    uint64_t image_size;      /* bytes (the whole region, 16 KiB multiple) */
    uint64_t entry_offset;    /* module_start - region start */
    uint64_t init_array_addr; /* absolute, set once the region address is known; 0: none */
    uint64_t init_array_count;
    char image_path[64];
    /* allocation requests (loader) and results (stub hook, game flip thread) */
    uint64_t heap_bytes;              /* CPU heap for the module */
    uint64_t gpu_try[GTAVI_GPU_TRIES]; /* GPU block sizes to try, largest first; 0 ends the list */
    uint64_t gpu_type, gpu_type_alt;  /* direct memory types for the GPU block (alt: tried when the first fails) */
    uint64_t region_base;             /* module region (CPU, mapped RW then made RWX by the loader) */
    int64_t region_rc;
    uint64_t heap_base;
    int64_t heap_rc;
    uint64_t gpu_base;
    uint64_t gpu_bytes; /* the size obtained (one of gpu_try) */
    uint64_t gpu_type_used;
    int64_t gpu_rc;     /* the last sceKernelAllocateDirectMemory / Map result of the GPU block */
    uint64_t avail_before, avail_after; /* largest free direct-memory run before / after the allocations (0: unknown) */
    int64_t avail_rc;
    /* coordination */
    uint64_t run;     /* 1 while the stub thread may keep waiting; the loader clears it */
    uint64_t calls;   /* stub hook invocations */
    uint64_t created; /* the stub thread was created */
    int64_t create_rc;
    uint64_t tid;
    uint64_t alloc_done;  /* the hook finished its allocations */
    uint64_t image_ready; /* loader: the image file is complete */
    uint64_t image_loaded; /* stub: 1 read, 2 short read, 3 open failed */
    uint64_t image_checksum; /* stub: FNV-1a 64 of the bytes read */
    uint64_t blob_ready; /* loader: the region is executable, call module_start */
    uint64_t called;     /* stub: module_start returned */
    int64_t call_result;
    uint64_t heartbeat;  /* stub thread: incremented while it waits */
    uint64_t exited;     /* stub thread: left its loop (no stub code runs on it any more) */
    /* the verified game layout (RVAs) */
    uint64_t rva_wave_pool, rva_active_mask, rva_cursors, rva_bank_pool, rva_mixer, rva_routes;
    uint64_t rva_swapchain, rva_display_cfg, rva_flip_index;
};

#define GTAVI_HANDOFF_END (GTAVI_HANDOFF_RVA + sizeof(struct gtavi_handoff))
#ifdef __cplusplus
static_assert(GTAVI_HANDOFF_RVA + sizeof(gtavi_handoff) <= GTAVI_SLOT_END_RVA, "handoff fits the verified-zero gap");
#else
_Static_assert(GTAVI_HANDOFF_RVA + sizeof(struct gtavi_handoff) <= GTAVI_SLOT_END_RVA,
               "handoff fits the verified-zero gap");
#endif

/* ---- the status mailbox (resident while the module runs) ----
 * gta6-subs-ps5: a different magic from gtavi-subs ("G6MB"), so either module sees the other's record as foreign data
 * and refuses to load next to it (both use the same handoff range), and a layer exchange appended to the record:
 *
 *   module  set_base[s], jobs_base[s], set_tiles: where layer set s keeps its tiles (colour tile i at
 *           set_base[s] + i * 64 KiB, HDR alpha tile i at set_base[s] + set_tiles * 64 KiB + i * 16 KiB) and its job
 *           table (GpuJob records, gpu_blend.h); all inside [gpu_base, gpu_base + gpu_bytes).
 *   module  offer: (gen << 8) | G6OV_OFFER_VALID | set - the set the writer may fill now. gen grows with every offer.
 *   writer  (g6-report, through kernel_proc_copyin) fills the offered set, writes pub_check = pub ^ G6OV_PUB_KEY, then
 *           pub = (seq << 32) | (hdr << 31) | (gen8 << 16) | (reuse << 15) | (extra << 8) | njobs, where gen8 = the offer's gen & 0x7fff.
 *           njobs counts pixel tiles and extra counts procedural jobs. Both zero clears the picture. It writes again only after a new offer (a new gen).
 *   module  takes a pub whose check matches, whose seq is new and whose gen8 names the current offer; flushes the
 *           set, publishes it to the flip hook, withdraws the offer and makes the next one once the GPU is done with
 *           the other set. shown_seq / shown_us: the last pub whose first blend completed (empty picture: when taken), with
 *           CLOCK_MONOTONIC microseconds (the clock g6-report's now_us() reads). */
#define GTAVI_MB_MAGIC 0x564F3647u /* "G6OV" */
#define GTAVI_MB_VERSION 2u
#define G6OV_OFFER_VALID 0x80u
#define G6OV_PUB_KEY UINT64_C(0x5055423647564F36)
#define GTAVI_MB_F_OWNER_LIVE 0x01u /* the module runs and refreshes heartbeat_ms */
#define GTAVI_MB_F_HOOKED 0x02u     /* its SetFlip hook is in the chain */
#define GTAVI_MB_F_BLENDING 0x04u   /* the hook records the blend */
/* The offer always names the free pixel bank. On REUSE the writer only fills the
 * alternate job page (selected by generation parity), referencing the front pixels. */
#define GTAVI_MB_F_SCALE 0x40u
#define GTAVI_MB_F_EQ 0x20u
#define GTAVI_MB_F_LYRICS 0x10u
#define G6OV_PUB_REUSE 0x8000u
#define G6OV_REUSE_OFF 0x1000u
#define GTAVI_MB_F_STOPPED 0x08u    /* stopped on request or after a failure; flips pass through */

struct gtavi_mailbox
{
    uint32_t magic;   /* GTAVI_MB_MAGIC, written last when claimed */
    uint16_t version; /* GTAVI_MB_VERSION */
    uint16_t size;    /* sizeof(struct gtavi_mailbox) */
    uint32_t seq;     /* odd while the module updates the body */
    uint32_t heartbeat_ms;
    uint32_t flags;   /* GTAVI_MB_F_* */
    uint32_t state;   /* the module's last state code (gtavi_subs_mod.cpp) */
    uint64_t module_base;
    uint64_t hook;    /* our hook entry */
    uint64_t next;    /* the chain's next */
    uint64_t flips;   /* hook calls */
    uint64_t blends;  /* blends recorded */
    uint64_t gpu_base, gpu_bytes;
    uint32_t stage;   /* GPU bring-up stage (gta6-subs-ps5; gtavi-subs: db_generation) */
    uint32_t hdr;
    /* layer exchange (gta6-subs-ps5) */
    uint64_t set_base[2];  /* +88 */
    uint64_t jobs_base[2]; /* +104 */
    uint32_t set_tiles;    /* +120 */
    uint32_t offer;        /* +124 */
    uint64_t pub_check;    /* +128 writer */
    uint64_t pub;          /* +136 writer */
    uint32_t shown_seq;    /* +144 */
    uint32_t taken;        /* +148 pubs taken */
    uint64_t shown_us;     /* +152 */
    uint32_t rejected;     /* +160 pubs refused (stale offer, bad check, too many jobs) */
    uint32_t front_jobs;   /* +164 jobs of the set the hook blends (0: nothing) */
    uint8_t reserved[GTAVI_MAILBOX_BYTES - 168];
};
#ifdef __cplusplus
static_assert(sizeof(gtavi_mailbox) == GTAVI_MAILBOX_BYTES, "mailbox size");
#else
_Static_assert(sizeof(struct gtavi_mailbox) == GTAVI_MAILBOX_BYTES, "mailbox size");
#endif

#endif /* GTAVI_HANDOFF_H */
