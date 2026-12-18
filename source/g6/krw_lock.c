// SPDX-License-Identifier: GPL-3.0-only
// The SDK's kernel R/W (crt1.o) shares one set of descriptors and is not thread safe. Upstream LPZ touches the
// kernel from one thread; the embedded reporter adds its session, audio and network threads next to the LPZ
// control thread. Two calls interleaving on the shared primitive left both threads blocked on the console
// (12-18: the control loop stopped at its first g6_tick, the reporter never sent DISPLAY, and the engine process
// outlived the game). krw.h is force-included into those sources and renames each kernel_* call to a krw_* twin
// here, which holds one recursive lock. Not -Wl,--wrap: LLD also redirected crt1.o's own calls (__crt_start,
// __rtld_init, __kernel_init run before pthread is usable) and the engine died before main() on the console.
#include <pthread.h>
#include <stdint.h>
#include <sys/types.h>
#include <ps5/kernel.h>

static pthread_mutex_t krw;
static pthread_once_t krw_once = PTHREAD_ONCE_INIT;
static void krw_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&krw, &a);
    pthread_mutexattr_destroy(&a);
}

#define KRW(ret, name, params, args)                                  \
    ret krw_##name params;                                            \
    ret krw_##name params {                                           \
        pthread_once(&krw_once, krw_init);                            \
        pthread_mutex_lock(&krw);                                     \
        ret r = kernel_##name args;                                   \
        pthread_mutex_unlock(&krw);                                   \
        return r;                                                     \
    }

KRW(int, proc_copyin, (pid_t pid, const void *buf, intptr_t addr, size_t len), (pid, buf, addr, len))
KRW(int, proc_copyout, (pid_t pid, intptr_t addr, void *buf, size_t len), (pid, addr, buf, len))
KRW(int32_t, copyin, (const void *udaddr, intptr_t kaddr, size_t len), (udaddr, kaddr, len))
KRW(int32_t, copyout, (intptr_t kaddr, void *udaddr, size_t len), (kaddr, udaddr, len))
KRW(uint64_t, proc_getlong, (pid_t pid, intptr_t addr), (pid, addr))
KRW(uint32_t, proc_getint, (pid_t pid, intptr_t addr), (pid, addr))
KRW(int, mprotect, (pid_t pid, intptr_t addr, size_t size, int prot), (pid, addr, size, prot))
KRW(int, get_vmem_protection, (pid_t pid, intptr_t addr, size_t len), (pid, addr, len))
KRW(intptr_t, get_proc, (pid_t pid), (pid))
KRW(uint32_t, get_fw_version, (void), ())
KRW(int, dynlib_handle, (pid_t pid, const char *basename, uint32_t *handle), (pid, basename, handle))
KRW(intptr_t, dynlib_dlsym, (pid_t pid, uint32_t handle, const char *sym), (pid, handle, sym))
KRW(intptr_t, dynlib_resolve, (pid_t pid, uint32_t handle, const char *nid), (pid, handle, nid))
KRW(intptr_t, dynlib_mapbase_addr, (pid_t pid, uint32_t handle), (pid, handle))
KRW(uint64_t, get_ucred_authid, (pid_t pid), (pid))
KRW(int32_t, set_ucred_authid, (pid_t pid, uint64_t authid), (pid, authid))
KRW(int32_t, get_ucred_caps, (pid_t pid, uint8_t caps[16]), (pid, caps))
KRW(int32_t, set_ucred_caps, (pid_t pid, const uint8_t caps[16]), (pid, caps))
