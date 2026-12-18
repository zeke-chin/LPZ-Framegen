/* game.c - see game.h. Process lookup and memory map check ported from gta6-subprobe src/gta6sub.c.
 * SPDX-License-Identifier: GPL-3.0-only */
#include "game.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/sysctl.h>
#include <sys/types.h>
#include <sys/user.h>
#include <ps5/kernel.h>

int sceKernelGetAppInfo(pid_t pid, void *info);

pid_t g_pid;
uint64_t g_base;

#define DISPLAY_CFG_RVA 0x0E7BBA80u
#define VM_MAX 8192
static struct { uint64_t a, b; int heap; } g_vm[VM_MAX];
static int g_nvm;
static FILE *g_lastread;

static int title_of(pid_t pid, char out[16]) {
    uint8_t info[0x100];
    size_t i, k;
    memset(info, 0, sizeof info);
    if (sceKernelGetAppInfo(pid, info)) return -1;
    for (i = 0; i + 9 <= sizeof info; i++) {
        for (k = 0; k < 9; k++) {
            uint8_t c = info[i + k];
            if (k < 4 ? (c < 'A' || c > 'Z') : (c < '0' || c > '9')) break;
        }
        if (k == 9) { memcpy(out, info + i, 9); out[9] = 0; return 0; }
    }
    return -1;
}

int game_active(pid_t pid) {
    char tid[16];
    return pid > 0 && !title_of(pid, tid) && !strcmp(tid, GTA_TITLE);
}

static int read_at(pid_t pid, uintptr_t addr, void *dst, size_t n) {
    return kernel_proc_copyout(pid, (intptr_t)addr, dst, n);
}

enum game_build game_verify(pid_t pid, uint64_t base) {
    if (!game_active(pid)) return GAME_UNKNOWN;
    return check_build(pid, base, read_at);
}

pid_t find_gta(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_PROC, 0};
    size_t sz = 0;
    uint8_t *buf, *p;
    pid_t found = -1;
    if (sysctl(mib, 4, NULL, &sz, NULL, 0) || !(buf = malloc(sz))) return -1;
    if (sysctl(mib, 4, buf, &sz, NULL, 0)) { free(buf); return -1; }
    for (p = buf; p < buf + sz;) {
        struct kinfo_proc *ki = (struct kinfo_proc *)p;
        if (ki->ki_structsize <= 0) break;
        p += ki->ki_structsize;
        if (ki->ki_pid <= 0 || strncmp(ki->ki_comm, "eboot.bin", 9)) continue;
        if (game_active(ki->ki_pid)) { found = ki->ki_pid; break; }
    }
    free(buf);
    return found;
}

uint64_t eboot_base(pid_t pid) {
    uint32_t h;
    if (kernel_dynlib_handle(pid, "eboot.bin", &h)) return 0;
    intptr_t b = kernel_dynlib_mapbase_addr(pid, h);
    return b > 0 ? (uint64_t)b : 0;
}

int rd(uint64_t a, void *v, size_t n) {
    if (a < 0x10000 || a >= 0x800000000000ull) return -1;
    return kernel_proc_copyout(g_pid, (intptr_t)a, v, n);
}
uint64_t rq(uint64_t a) { uint64_t v = 0; rd(a, &v, 8); return v; }
uint32_t rdw(uint64_t a) { uint32_t v = 0; rd(a, &v, 4); return v; }

int plausible_ptr(uint64_t p) { return p >= 0x100000ull && p < 0x800000000000ull && !(p & 3); }

void vm_refresh(void) {
    int mib[4] = {CTL_KERN, KERN_PROC, KERN_PROC_VMMAP, g_pid};
    size_t len = 0;
    char *buf, *p;
    g_nvm = 0;
    if (!g_lastread) g_lastread = fopen(G6_ROOT "/lastread.txt", "w");
    if (sysctl(mib, 4, NULL, &len, NULL, 0) || !len) return;
    len += len / 4;
    if (!(buf = malloc(len))) return;
    if (sysctl(mib, 4, buf, &len, NULL, 0)) { free(buf); return; }
    for (p = buf; p < buf + len && g_nvm < VM_MAX;) {
        struct kinfo_vmentry *e = (struct kinfo_vmentry *)p;
        if (e->kve_structsize <= 0) break;
        p += e->kve_structsize;
        if ((e->kve_protection & (KVME_PROT_READ | KVME_PROT_WRITE | KVME_PROT_EXEC)) != (KVME_PROT_READ | KVME_PROT_WRITE)) continue;
        if (e->kve_start < g_base) continue;              /* nothing below the eboot image is read */
        g_vm[g_nvm].a = e->kve_start; g_vm[g_nvm].b = e->kve_end;
        g_vm[g_nvm].heap = e->kve_start >= 0x1000000000ull;   /* the game heap lives at 0x10_0000_0000 and up */
        g_nvm++;
    }
    free(buf);
}

int vm_regions(void) { return g_nvm; }

static int in_vm(uint64_t a, size_t n, int heap_only) {
    int lo = 0, hi = g_nvm - 1;
    while (lo <= hi) {                    /* kinfo_vmentry comes sorted by address */
        int m = (lo + hi) / 2;
        if (a < g_vm[m].a) hi = m - 1;
        else if (a >= g_vm[m].b) lo = m + 1;
        else return n <= g_vm[m].b - a && (!heap_only || g_vm[m].heap);
    }
    return 0;
}

int vm_contains_rw(uint64_t a, size_t n) { return in_vm(a, n, 0); }

static int rd_vm(uint64_t a, void *v, size_t n, int heap_only) {
    if (!in_vm(a, n, heap_only)) return -1;
    if (g_lastread && heap_only) {   /* the wave reader does thousands of reads a second: not logged */
        rewind(g_lastread);
        fprintf(g_lastread, "%llx %zu          \n", (unsigned long long)a, n);
        fflush(g_lastread);
    }
    return kernel_proc_copyout(g_pid, (intptr_t)a, v, n);
}
int rd_safe(uint64_t a, void *v, size_t n) { return rd_vm(a, v, n, 1); }
int rd_mapped(uint64_t a, void *v, size_t n) { return rd_vm(a, v, n, 0); }

int game_display(uint16_t *w, uint16_t *h, uint8_t *hdr) {
    uint8_t cfg[0x48];
    if (rd(g_base + DISPLAY_CFG_RVA, cfg, sizeof cfg)) return -1;
    uint32_t width = u32at(cfg, 0x04), height = u32at(cfg, 0x08), mode = u32at(cfg, 0x14);
    if (width < 640 || width > 7680 || height < 360 || height > 4320) return -1;
    *w = (uint16_t)width; *h = (uint16_t)height;
    *hdr = mode == 0x18;                   /* 0x18 = HDR10 observed; the SDR value is not recorded yet */
    return 0;
}
