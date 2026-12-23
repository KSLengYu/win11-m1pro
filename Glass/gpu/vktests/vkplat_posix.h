/* SPDX-License-Identifier: MIT */
/*
 * vkplat_posix.h -- the few Win32 names vkcube/vkladder use, for the Linux
 * (AArch64, glibc) build of the same sources.
 *
 * The Windows build never includes this file: every Windows code path keeps
 * calling the real Win32 API. On Linux the programs are offscreen-only, so
 * only timing, sleeping, the watchdog thread and process exit need a stand-in.
 * Vulkan is still resolved at run time (dlopen("libvulkan.so.1")), so the
 * binaries start where no loader is installed and can report that fact.
 *
 * SPDX-License-Identifier: MIT
 */
#ifndef VKPLAT_POSIX_H
#define VKPLAT_POSIX_H

#ifdef _WIN32
#error "vkplat_posix.h is for the non-Windows build only"
#endif

/* dlinfo(); must precede every system header, so include this file first. */
#ifndef _GNU_SOURCE
#define _GNU_SOURCE
#endif

#include <dlfcn.h>
#include <link.h>
#include <pthread.h>
#include <signal.h>
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include <unistd.h>

/* vkmini.h spells the Vulkan calling convention as __stdcall, which is the
 * platform default (and ignored) on ARM64 Windows. AAPCS64 has one
 * convention, so it expands to nothing here. */
#define __stdcall

typedef uint32_t DWORD;
typedef long LONG;
typedef void *LPVOID;
#define WINAPI
#define MAX_PATH 4096
#define ARRAYSIZE(a) (sizeof(a) / sizeof((a)[0]))

static inline void Sleep(DWORD ms)
{
    struct timespec ts = { (time_t)(ms / 1000u), (long)(ms % 1000u) * 1000000L };
    while (nanosleep(&ts, &ts) != 0) {
    }
}

static inline void ExitProcess(unsigned code)
{
    fflush(stdout);
    fflush(stderr);
    _exit((int)code);
}

static inline LONG InterlockedCompareExchange(volatile LONG *p, LONG xchg, LONG cmp)
{
    return __sync_val_compare_and_swap(p, cmp, xchg);
}

static inline LONG InterlockedExchange(volatile LONG *p, LONG v)
{
    return __atomic_exchange_n(p, v, __ATOMIC_SEQ_CST);
}

static inline double vkplat_now_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (double)ts.tv_sec * 1000.0 + (double)ts.tv_nsec / 1.0e6;
}

/* CreateThread(NULL, 0, fn, arg, 0, NULL) for a detached watchdog thread. */
typedef DWORD (*vkplat_thread_fn)(LPVOID);
struct vkplat_thread_start { vkplat_thread_fn fn; LPVOID arg; };
static struct vkplat_thread_start vkplat_thread_slot;

static void *vkplat_thread_tramp(void *p)
{
    struct vkplat_thread_start *s = (struct vkplat_thread_start *)p;
    s->fn(s->arg);
    return NULL;
}

static inline void *CreateThread(void *attr, size_t stack, vkplat_thread_fn fn,
                                 LPVOID arg, DWORD flags, DWORD *id)
{
    pthread_t t;
    (void)attr; (void)stack; (void)flags; (void)id;
    vkplat_thread_slot.fn = fn;
    vkplat_thread_slot.arg = arg;
    if (pthread_create(&t, NULL, vkplat_thread_tramp, &vkplat_thread_slot) != 0)
        return NULL;
    pthread_detach(t);
    return (void *)1;
}

/* The Linux counterpart of vkfault.h: name the signal and the faulting
 * address on stdout (the serial console), then exit with 128+signo. A core
 * dump is useless on a RAM-only target; one line on the console is not. */
static void vkplat_fault_handler(int sig, siginfo_t *si, void *uc)
{
    char buf[160];
    int n;
    (void)uc;
    n = snprintf(buf, sizeof buf, "\nFAULT signal=%d (%s) addr=%p -- see dmesg for the GPU side\n",
                 sig, sig == SIGSEGV ? "SIGSEGV" : sig == SIGBUS ? "SIGBUS" :
                      sig == SIGILL ? "SIGILL" : sig == SIGFPE ? "SIGFPE" : "SIGABRT",
                 si ? si->si_addr : NULL);
    if (n > 0) {
        ssize_t w = write(1, buf, (size_t)n);
        (void)w;
    }
    _exit(128 + sig);
}

static inline void vkfault_install(void)
{
    static const int sigs[] = { SIGSEGV, SIGBUS, SIGILL, SIGFPE, SIGABRT };
    struct sigaction sa;
    memset(&sa, 0, sizeof sa);
    sa.sa_sigaction = vkplat_fault_handler;
    sa.sa_flags = SA_SIGINFO | SA_RESETHAND;
    for (size_t i = 0; i < sizeof sigs / sizeof sigs[0]; i++)
        sigaction(sigs[i], &sa, NULL);
}

/* dlopen the loader and report the path it resolved to. */
static inline void *vkplat_open_loader(char *path, size_t path_size)
{
    void *h = dlopen("libvulkan.so.1", RTLD_NOW | RTLD_LOCAL);
    if (!h)
        return NULL;
    struct link_map *lm = NULL;
    if (dlinfo(h, RTLD_DI_LINKMAP, &lm) == 0 && lm && lm->l_name)
        snprintf(path, path_size, "%s", lm->l_name);
    else
        snprintf(path, path_size, "libvulkan.so.1");
    return h;
}

#endif /* VKPLAT_POSIX_H */
