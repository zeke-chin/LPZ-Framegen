// SPDX-License-Identifier: GPL-3.0-only
// Force-included (-include) into the embedded engine and report sources, never into krw_lock.c. Every call the
// code makes to a kernel_* R/W entry point goes to a krw_* twin that holds one recursive lock (see krw_lock.c).
// The SDK start-up code in crt1.o keeps calling the real functions: it runs before pthread is usable.
#pragma once
#include <stdint.h>
#include <sys/types.h>
#include <ps5/kernel.h>
int krw_proc_copyin(pid_t pid, const void *buf, intptr_t addr, size_t len);
int krw_proc_copyout(pid_t pid, intptr_t addr, void *buf, size_t len);
int32_t krw_copyin(const void *udaddr, intptr_t kaddr, size_t len);
int32_t krw_copyout(intptr_t kaddr, void *udaddr, size_t len);
uint64_t krw_proc_getlong(pid_t pid, intptr_t addr);
uint32_t krw_proc_getint(pid_t pid, intptr_t addr);
int krw_mprotect(pid_t pid, intptr_t addr, size_t size, int prot);
int krw_get_vmem_protection(pid_t pid, intptr_t addr, size_t len);
intptr_t krw_get_proc(pid_t pid);
uint32_t krw_get_fw_version(void);
int krw_dynlib_handle(pid_t pid, const char *basename, uint32_t *handle);
intptr_t krw_dynlib_dlsym(pid_t pid, uint32_t handle, const char *sym);
intptr_t krw_dynlib_resolve(pid_t pid, uint32_t handle, const char *nid);
intptr_t krw_dynlib_mapbase_addr(pid_t pid, uint32_t handle);
uint64_t krw_get_ucred_authid(pid_t pid);
int32_t krw_set_ucred_authid(pid_t pid, uint64_t authid);
int32_t krw_get_ucred_caps(pid_t pid, uint8_t caps[16]);
int32_t krw_set_ucred_caps(pid_t pid, const uint8_t caps[16]);
#define kernel_proc_copyin(...) krw_proc_copyin(__VA_ARGS__)
#define kernel_proc_copyout(...) krw_proc_copyout(__VA_ARGS__)
#define kernel_copyin(...) krw_copyin(__VA_ARGS__)
#define kernel_copyout(...) krw_copyout(__VA_ARGS__)
#define kernel_proc_getlong(...) krw_proc_getlong(__VA_ARGS__)
#define kernel_proc_getint(...) krw_proc_getint(__VA_ARGS__)
#define kernel_mprotect(...) krw_mprotect(__VA_ARGS__)
#define kernel_get_vmem_protection(...) krw_get_vmem_protection(__VA_ARGS__)
#define kernel_get_proc(...) krw_get_proc(__VA_ARGS__)
#define kernel_get_fw_version() krw_get_fw_version()
#define kernel_dynlib_handle(...) krw_dynlib_handle(__VA_ARGS__)
#define kernel_dynlib_dlsym(...) krw_dynlib_dlsym(__VA_ARGS__)
#define kernel_dynlib_resolve(...) krw_dynlib_resolve(__VA_ARGS__)
#define kernel_dynlib_mapbase_addr(...) krw_dynlib_mapbase_addr(__VA_ARGS__)
#define kernel_get_ucred_authid(...) krw_get_ucred_authid(__VA_ARGS__)
#define kernel_set_ucred_authid(...) krw_set_ucred_authid(__VA_ARGS__)
#define kernel_get_ucred_caps(...) krw_get_ucred_caps(__VA_ARGS__)
#define kernel_set_ucred_caps(...) krw_set_ucred_caps(__VA_ARGS__)
