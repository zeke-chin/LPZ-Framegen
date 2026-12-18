// SPDX-License-Identifier: GPL-3.0-only
// The SDK's kernel R/W (crt1.o) shares one set of descriptors and is not thread safe. Upstream LPZ touches the
// kernel from one thread; the embedded reporter adds its session, audio and network threads next to the LPZ
// control thread. Two calls interleaving on the shared primitive left both threads blocked on the console
// (12-18: the control loop stopped at its first g6_tick, the reporter never sent DISPLAY, and the engine process
// outlived the game). The embedded engine is linked with -Wl,--wrap for every kernel_* entry point the code
// calls, so each call runs under one recursive lock. Calls inside crt1.o stay unwrapped and already hold it.
#include <pthread.h>
#include <stdint.h>
#include <sys/types.h>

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
    ret __real_##name params;                                         \
    ret __wrap_##name params {                                        \
        pthread_once(&krw_once, krw_init);                            \
        pthread_mutex_lock(&krw);                                     \
        ret r = __real_##name args;                                   \
        pthread_mutex_unlock(&krw);                                   \
        return r;                                                     \
    }

KRW(int, kernel_proc_copyin, (pid_t pid, const void *buf, intptr_t addr, size_t len), (pid, buf, addr, len))
KRW(int, kernel_proc_copyout, (pid_t pid, intptr_t addr, void *buf, size_t len), (pid, addr, buf, len))
KRW(int32_t, kernel_copyin, (const void *udaddr, intptr_t kaddr, size_t len), (udaddr, kaddr, len))
KRW(int32_t, kernel_copyout, (intptr_t kaddr, void *udaddr, size_t len), (kaddr, udaddr, len))
KRW(uint64_t, kernel_proc_getlong, (pid_t pid, intptr_t addr), (pid, addr))
KRW(uint32_t, kernel_proc_getint, (pid_t pid, intptr_t addr), (pid, addr))
KRW(int, kernel_mprotect, (pid_t pid, intptr_t addr, size_t size, int prot), (pid, addr, size, prot))
KRW(int, kernel_get_vmem_protection, (pid_t pid, intptr_t addr, size_t len), (pid, addr, len))
KRW(intptr_t, kernel_get_proc, (pid_t pid), (pid))
KRW(uint32_t, kernel_get_fw_version, (void), ())
KRW(int, kernel_dynlib_handle, (pid_t pid, const char *basename, uint32_t *handle), (pid, basename, handle))
KRW(intptr_t, kernel_dynlib_dlsym, (pid_t pid, uint32_t handle, const char *sym), (pid, handle, sym))
KRW(intptr_t, kernel_dynlib_resolve, (pid_t pid, uint32_t handle, const char *nid), (pid, handle, nid))
KRW(intptr_t, kernel_dynlib_mapbase_addr, (pid_t pid, uint32_t handle), (pid, handle))
KRW(uint64_t, kernel_get_ucred_authid, (pid_t pid), (pid))
KRW(int32_t, kernel_set_ucred_authid, (pid_t pid, uint64_t authid), (pid, authid))
KRW(int32_t, kernel_get_ucred_caps, (pid_t pid, uint8_t caps[16]), (pid, caps))
KRW(int32_t, kernel_set_ucred_caps, (pid_t pid, const uint8_t caps[16]), (pid, caps))
