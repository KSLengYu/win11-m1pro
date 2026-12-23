/* SPDX-License-Identifier: MIT */
/*
 * Hardware TSO vs Weak-ARM64 Litmus Test (builds for both native ARM64 and x64!).
 *
 * Tests two litmus patterns across pinned physical cores (cpuA, cpuB):
 *   1. MP (Message Passing):
 *      Thread A: data = iter; <compiler barrier only>; flag = iter;
 *      Thread B: r0 = flag;   <compiler barrier only>; r1 = data;
 *      Reordering (r0 == iter && r1 != iter):
 *        - ALLOWED under weak ARM64 (ACTLR_EL1.TSOEN == 0)
 *        - FORBIDDEN under hardware TSO (ACTLR_EL1.TSOEN == 1) and x86 TSO!
 *
 *   2. SB (Store Buffering - positive control):
 *      Thread A: x = 1; r0 = y;
 *      Thread B: y = 1; r1 = x;
 *      Reordering (r0 == 0 && r1 == 0):
 *        - ALLOWED under BOTH weak ARM64 and TSO!
 *        - Proves both threads are running truly concurrently on distinct cores.
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#if defined(__aarch64__) || defined(_M_ARM64)
#define ARCH_NAME "ARM64"
static inline void cpu_relax(void) { __asm__ __volatile__("yield" ::: "memory"); }
#elif defined(__x86_64__) || defined(_M_X64)
#define ARCH_NAME "x64"
static inline void cpu_relax(void) { __asm__ __volatile__("pause" ::: "memory"); }
#else
#define ARCH_NAME "unknown"
static inline void cpu_relax(void) { __asm__ __volatile__("" ::: "memory"); }
#endif

static inline void compiler_barrier(void) {
    __asm__ __volatile__("" ::: "memory");
}

static inline uint32_t xorshift32(uint32_t &s) {
    s ^= s << 13;
    s ^= s >> 17;
    s ^= s << 5;
    return s;
}

/* Keep every shared variable on its own 128-byte Apple Silicon cache line */
struct alignas(128) SharedState {
    alignas(128) std::atomic<uint32_t> go{0};
    alignas(128) std::atomic<uint32_t> doneA{0};
    alignas(128) std::atomic<uint32_t> doneB{0};

    /* MP variables */
    alignas(128) volatile uint32_t mp_data{0};
    alignas(128) volatile uint32_t mp_flag{0};

    /* SB variables */
    alignas(128) volatile uint32_t sb_x{0};
    alignas(128) volatile uint32_t sb_y{0};
    alignas(128) uint32_t sb_r0{0};
    alignas(128) uint32_t sb_r1{0};

    /* Results */
    alignas(128) uint64_t mp_reorders{0};
    alignas(128) uint64_t mp_seen{0};
    alignas(128) uint64_t sb_reorders{0};
};

static SharedState g_st;
static uint32_t g_iters = 500000;
static int g_cpuA = 6;
static int g_cpuB = 7;
static int g_mode = 0; /* 0 = MP, 1 = SB */
static volatile int g_stop = 0;

static void pin_current_thread(int cpu) {
    DWORD_PTR mask = (DWORD_PTR)1ULL << cpu;
    if (SetThreadAffinityMask(GetCurrentThread(), mask) == 0) {
        fprintf(stderr, "WARN: SetThreadAffinityMask(cpu=%d) failed err=%lu\n", cpu, GetLastError());
    }
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
}

static DWORD WINAPI worker_A(LPVOID) {
    pin_current_thread(g_cpuA);
    uint32_t rng = 0x12345678u;
    uint32_t last = 0;
    while (!g_stop) {
        uint32_t cur;
        while ((cur = g_st.go.load(std::memory_order_acquire)) == last) {
            if (g_stop) return 0;
            cpu_relax();
        }
        last = cur;
        if (g_stop) break;

        /* Tiny randomized jitter to align store/load pipelines across cores */
        uint32_t d = xorshift32(rng) & 15u;
        for (volatile uint32_t k = 0; k < d; k++) {}

        if (g_mode == 0) {
            /* MP Producer: plain stores with NO hardware barrier */
            g_st.mp_data = cur;
            compiler_barrier();
            g_st.mp_flag = cur;
        } else {
            /* SB Thread A: plain store then plain load */
            g_st.sb_x = 1;
            compiler_barrier();
            g_st.sb_r0 = g_st.sb_y;
        }
        g_st.doneA.store(cur, std::memory_order_release);
    }
    return 0;
}

static DWORD WINAPI worker_B(LPVOID) {
    pin_current_thread(g_cpuB);
    uint32_t rng = 0x9E3779B9u;
    uint32_t last = 0;
    while (!g_stop) {
        uint32_t cur;
        while ((cur = g_st.go.load(std::memory_order_acquire)) == last) {
            if (g_stop) return 0;
            cpu_relax();
        }
        last = cur;
        if (g_stop) break;

        uint32_t d = xorshift32(rng) & 15u;
        for (volatile uint32_t k = 0; k < d; k++) {}

        if (g_mode == 0) {
            /* MP Consumer: plain loads with NO hardware barrier */
            uint32_t f = g_st.mp_flag;
            compiler_barrier();
            uint32_t v = g_st.mp_data;
            if (f == cur) {
                g_st.mp_seen++;
                if (v != cur) {
                    g_st.mp_reorders++;
                }
            }
        } else {
            /* SB Thread B: plain store then plain load */
            g_st.sb_y = 1;
            compiler_barrier();
            g_st.sb_r1 = g_st.sb_x;
        }
        g_st.doneB.store(cur, std::memory_order_release);
    }
    return 0;
}

static double qpc_ms(LARGE_INTEGER t0, LARGE_INTEGER t1, LARGE_INTEGER freq) {
    return (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
}

static void run_test(int mode, const char *label, uint32_t iters) {
    g_mode = mode;
    g_stop = 0;
    g_st.go.store(0, std::memory_order_relaxed);
    g_st.doneA.store(0, std::memory_order_relaxed);
    g_st.doneB.store(0, std::memory_order_relaxed);
    g_st.mp_data = 0;
    g_st.mp_flag = 0;
    g_st.mp_reorders = 0;
    g_st.mp_seen = 0;
    g_st.sb_reorders = 0;

    HANDLE hA = CreateThread(NULL, 0, worker_A, NULL, 0, NULL);
    HANDLE hB = CreateThread(NULL, 0, worker_B, NULL, 0, NULL);

    LARGE_INTEGER freq, t0, t1;
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&t0);

    for (uint32_t i = 1; i <= iters; i++) {
        g_st.sb_x = 0;
        g_st.sb_y = 0;
        g_st.sb_r0 = 1;
        g_st.sb_r1 = 1;
        std::atomic_thread_fence(std::memory_order_seq_cst);

        g_st.go.store(i, std::memory_order_release);
        while (g_st.doneA.load(std::memory_order_acquire) != i) cpu_relax();
        while (g_st.doneB.load(std::memory_order_acquire) != i) cpu_relax();

        if (mode == 1 && g_st.sb_r0 == 0 && g_st.sb_r1 == 0) {
            g_st.sb_reorders++;
        }
    }

    QueryPerformanceCounter(&t1);
    g_stop = 1;
    g_st.go.store(iters + 1, std::memory_order_release);
    WaitForSingleObject(hA, INFINITE);
    WaitForSingleObject(hB, INFINITE);
    CloseHandle(hA);
    CloseHandle(hB);

    double ms = qpc_ms(t0, t1, freq);
    if (mode == 0) {
        printf("[%s] MP (CPU%d->CPU%d) iters=%u seen=%llu REORDERS=%llu (%.1f ms)\n",
               ARCH_NAME, g_cpuA, g_cpuB, iters,
               (unsigned long long)g_st.mp_seen,
               (unsigned long long)g_st.mp_reorders, ms);
    } else {
        printf("[%s] SB (CPU%d<->CPU%d) iters=%u REORDERS=%llu (%.1f ms)\n",
               ARCH_NAME, g_cpuA, g_cpuB, iters,
               (unsigned long long)g_st.sb_reorders, ms);
    }
}

int main(int argc, char **argv) {
    int restore_affinity = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--cpuA") == 0 && i + 1 < argc) g_cpuA = atoi(argv[++i]);
        else if (strcmp(argv[i], "--cpuB") == 0 && i + 1 < argc) g_cpuB = atoi(argv[++i]);
        else if (strcmp(argv[i], "--iters") == 0 && i + 1 < argc) g_iters = (uint32_t)strtoul(argv[++i], NULL, 10);
        else if (strcmp(argv[i], "--restore-affinity") == 0) restore_affinity = 1;
    }

    DWORD_PTR procMask = 0, sysMask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask);
    printf("[%s] Initial Affinity: proc=0x%llx sys=0x%llx\n",
           ARCH_NAME, (unsigned long long)procMask, (unsigned long long)sysMask);

    if (restore_affinity && procMask != sysMask) {
        BOOL ok = SetProcessAffinityMask(GetCurrentProcess(), sysMask);
        GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask);
        printf("[%s] Restored Affinity (ok=%d): proc=0x%llx sys=0x%llx\n",
               ARCH_NAME, ok ? 1 : 0, (unsigned long long)procMask, (unsigned long long)sysMask);
    }

    /* Pin coordinator away from workers */
    int coord = 0;
    for (int c = 0; c < 64; c++) {
        if (c != g_cpuA && c != g_cpuB && ((procMask >> c) & 1ULL)) { coord = c; break; }
    }
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1ULL << coord);

    run_test(0, "MP", g_iters);
    run_test(1, "SB", g_iters / 2);
    return 0;
}
