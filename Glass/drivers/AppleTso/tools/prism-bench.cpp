/* SPDX-License-Identifier: MIT */
/*
 * prism-bench.cpp - Comprehensive Native ARM64 vs x64-under-Prism Apple Silicon Benchmark Suite.
 *
 * Compile twice:
 *   aarch64-w64-mingw32-clang++ -O2 -static -o prism-bench-arm64.exe prism-bench.cpp
 *   x86_64-w64-mingw32-clang++  -O2 -static -o prism-bench-x64.exe   prism-bench.cpp
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <cmath>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <vector>
#include <algorithm>

#if defined(__aarch64__) || defined(_M_ARM64)
#define ARCH_NAME "ARM64"
static inline void cpu_relax(void) { __asm__ __volatile__("yield" ::: "memory"); }
#elif defined(__x86_64__) || defined(_M_X64)
#if defined(__AVX2__)
#define ARCH_NAME "x64-AVX2"
#else
#define ARCH_NAME "x64-SSE"
#endif
#include <cpuid.h>
static inline void cpu_relax(void) { __asm__ __volatile__("pause" ::: "memory"); }
static void print_x64_cpuid(void) {
    unsigned int eax = 0, ebx = 0, ecx = 0, edx = 0;
    char brand[49] = {};
    if (__get_cpuid_max(0x80000000u, NULL) >= 0x80000004u) {
        for (unsigned int i = 0; i < 3; i++) {
            __cpuid(0x80000002u + i, eax, ebx, ecx, edx);
            memcpy(brand + i * 16 + 0, &eax, 4);
            memcpy(brand + i * 16 + 4, &ebx, 4);
            memcpy(brand + i * 16 + 8, &ecx, 4);
            memcpy(brand + i * 16 + 12, &edx, 4);
        }
    }
    __cpuid(1, eax, ebx, ecx, edx);
    int sse42  = (ecx >> 20) & 1;
    int popcnt = (ecx >> 23) & 1;
    int aes    = (ecx >> 25) & 1;
    int osxsave = (ecx >> 27) & 1;
    int avx    = (ecx >> 28) & 1;
    int f16c   = (ecx >> 29) & 1;
    int fma    = (ecx >> 12) & 1;
    unsigned int b7 = 0, c7 = 0, d7 = 0, a7 = 0;
    if (__get_cpuid_max(0, NULL) >= 7) {
        __cpuid_count(7, 0, a7, b7, c7, d7);
    }
    int bmi1 = (b7 >> 3) & 1;
    int avx2 = (b7 >> 5) & 1;
    int bmi2 = (b7 >> 8) & 1;
    int sha  = (b7 >> 29) & 1;
    int avx512f = (b7 >> 16) & 1;
    printf("cpuid_brand=\"%s\"\n", brand);
    printf("cpuid_isa: SSE4.2=%d POPCNT=%d AES=%d OSXSAVE=%d AVX=%d FMA=%d F16C=%d BMI1=%d AVX2=%d BMI2=%d SHA=%d AVX512F=%d\n",
           sse42, popcnt, aes, osxsave, avx, fma, f16c, bmi1, avx2, bmi2, sha, avx512f);
}
#else
#define ARCH_NAME "unknown"
static inline void cpu_relax(void) { __asm__ __volatile__("" ::: "memory"); }
#endif

static inline void compiler_barrier(void) {
    __asm__ __volatile__("" ::: "memory");
}

static double now_sec(void) {
    static LARGE_INTEGER freq = {};
    if (freq.QuadPart == 0) QueryPerformanceFrequency(&freq);
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return (double)t.QuadPart / (double)freq.QuadPart;
}

static void pin_cpu(int cpu) {
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1ULL << cpu);
}

/* 0. Measure real CPU clock via 1-cycle-latency dependent integer add chain */
static double measure_clock_ghz(int cpu) {
    pin_cpu(cpu);
    Sleep(5);
    const uint64_t N = 100000000ULL; /* 100M dependent adds */
    uint64_t x = 1;
    double t0 = now_sec();
#if defined(__aarch64__) || defined(_M_ARM64)
    uint64_t cnt = N / 8;
    __asm__ __volatile__(
        "1:\n"
        "add %0, %0, #1\n add %0, %0, #1\n add %0, %0, #1\n add %0, %0, #1\n"
        "add %0, %0, #1\n add %0, %0, #1\n add %0, %0, #1\n add %0, %0, #1\n"
        "subs %1, %1, #1\n b.ne 1b\n"
        : "+r"(x), "+r"(cnt) :: "cc"
    );
#elif defined(__x86_64__) || defined(_M_X64)
    uint64_t cnt = N / 8;
    __asm__ __volatile__(
        "1:\n"
        "add $1, %0\n add $1, %0\n add $1, %0\n add $1, %0\n"
        "add $1, %0\n add $1, %0\n add $1, %0\n add $1, %0\n"
        "sub $1, %1\n jnz 1b\n"
        : "+r"(x), "+r"(cnt) :: "cc"
    );
#endif
    double dt = now_sec() - t0;
    volatile uint64_t sink = x;
    (void)sink;
    return ((double)N / dt) / 1e9;
}

/* 1. Single-thread interleaved store/load hash-table update (barrier-sensitive!) */
static double bench_st_store_load(int cpu, uint64_t *checksum) {
    pin_cpu(cpu);
    const uint32_t SIZE = 1u << 16; /* 64K entries = 512 KB (fits in L2) */
    const uint32_t MASK = SIZE - 1;
    std::vector<uint64_t> table_buf(SIZE);
    volatile uint64_t *table = table_buf.data();
    for (uint32_t i = 0; i < SIZE; i++) table[i] = i * 0x9e3779b97f4a7c15ULL;

    const uint64_t OPS = 40000000ULL; /* 40M store+load pairs */
    uint64_t h = 0x123456789abcdef0ULL;
    double t0 = now_sec();
    for (uint64_t i = 0; i < OPS; i++) {
        uint32_t idx1 = (uint32_t)(h & MASK);
        uint32_t idx2 = (uint32_t)((h >> 16) & MASK);
        uint64_t v = table[idx1];
        table[idx2] = v ^ (h + i);
        compiler_barrier();
        uint64_t v2 = table[(idx2 + 17) & MASK];
        table[(idx1 + 31) & MASK] = v2 + 1;
        h = (h * 6364136223846793005ULL + 1442695040888963407ULL) ^ v ^ v2;
    }
    double dt = now_sec() - t0;
    *checksum = h;
    return (double)OPS / dt / 1e6; /* M ops/s */
}

/* 2. Single-thread integer + flag-heavy + branchy workload (CRC/quicksort/hash) */
static double bench_int_branch_flags(int cpu, uint64_t *checksum) {
    pin_cpu(cpu);
    const size_t N = 262144;
    std::vector<uint32_t> orig(N), arr(N);
    uint32_t s = 0xdeadbeefu;
    for (size_t i = 0; i < N; i++) {
        s ^= s << 13; s ^= s >> 17; s ^= s << 5;
        orig[i] = s;
    }

    const int ROUNDS = 8;
    uint64_t acc = 0;
    double t0 = now_sec();
    for (int r = 0; r < ROUNDS; r++) {
        memcpy(arr.data(), orig.data(), N * sizeof(uint32_t));
        std::sort(arr.begin(), arr.end());
        uint32_t crc = 0xffffffffu;
        for (size_t i = 0; i < N; i++) {
            uint32_t v = arr[i] ^ (uint32_t)r;
            for (int b = 0; b < 8; b++) {
                uint32_t m = -(int32_t)((crc ^ v) & 1u);
                crc = (crc >> 1) ^ (0xedb88320u & m);
                v >>= 1;
            }
        }
        acc ^= crc;
    }
    double dt = now_sec() - t0;
    *checksum = acc;
    return ((double)N * ROUNDS) / dt / 1e6; /* M elems/s */
}

/* 3. Single-thread FP32 GEMM (SIMD/vectorization workload) */
static double bench_fp32_gemm(int cpu, uint64_t *checksum) {
    pin_cpu(cpu);
    const int M = 256;
    std::vector<float> A(M * M), B(M * M), C(M * M, 0.0f);
    for (int i = 0; i < M * M; i++) {
        A[i] = (float)((i % 97) - 48) * 0.01f;
        B[i] = (float)(((i * 7) % 89) - 44) * 0.01f;
    }
    const int ROUNDS = 20;
    double t0 = now_sec();
    for (int r = 0; r < ROUNDS; r++) {
        for (int i = 0; i < M; i++) {
            float *ci = &C[i * M];
            const float *ai = &A[i * M];
            for (int k = 0; k < M; k++) {
                float aik = ai[k];
                const float *bk = &B[k * M];
                for (int j = 0; j < M; j++) {
                    ci[j] += aik * bk[j];
                }
            }
        }
    }
    double dt = now_sec() - t0;
    double sum = 0;
    for (float v : C) sum += v;
    *checksum = (uint64_t)(llabs((long long)(sum * 1000.0)));
    double gflops = (2.0 * M * M * M * ROUNDS) / dt / 1e9;
    return gflops;
}

/* 4. Multi-threaded SPSC lock-free ring buffer (2 P-cores: CPU7 <-> CPU8) */
struct alignas(128) SpscRing {
    static constexpr uint32_t CAP = 4096;
    static constexpr uint32_t MASK = CAP - 1;
    alignas(128) std::atomic<uint32_t> head{0};
    alignas(128) std::atomic<uint32_t> tail{0};
    alignas(128) uint64_t buf[CAP];
};

struct SpscArgs {
    SpscRing *ring;
    uint32_t count;
    int cpu;
    uint64_t sum;
};

static DWORD WINAPI spsc_producer(LPVOID p) {
    SpscArgs *a = (SpscArgs *)p;
    pin_cpu(a->cpu);
    SpscRing *r = a->ring;
    uint32_t t = 0;
    for (uint32_t i = 1; i <= a->count; i++) {
        while ((t - r->head.load(std::memory_order_acquire)) >= SpscRing::CAP) {
            cpu_relax();
        }
        r->buf[t & SpscRing::MASK] = (uint64_t)i * 2654435761ULL;
        t++;
        r->tail.store(t, std::memory_order_release);
    }
    return 0;
}

static DWORD WINAPI spsc_consumer(LPVOID p) {
    SpscArgs *a = (SpscArgs *)p;
    pin_cpu(a->cpu);
    SpscRing *r = a->ring;
    uint32_t h = 0;
    uint64_t s = 0;
    for (uint32_t i = 1; i <= a->count; i++) {
        while (h == r->tail.load(std::memory_order_acquire)) {
            cpu_relax();
        }
        s ^= r->buf[h & SpscRing::MASK];
        h++;
        r->head.store(h, std::memory_order_release);
    }
    a->sum = s;
    return 0;
}

static double bench_mt_spsc(int cpuP, int cpuC, uint64_t *checksum) {
    static SpscRing ring;
    ring.head.store(0, std::memory_order_relaxed);
    ring.tail.store(0, std::memory_order_relaxed);
    const uint32_t COUNT = 20000000u; /* 20M messages */
    SpscArgs ap = { &ring, COUNT, cpuP, 0 };
    SpscArgs ac = { &ring, COUNT, cpuC, 0 };

    double t0 = now_sec();
    HANDLE hP = CreateThread(NULL, 0, spsc_producer, &ap, 0, NULL);
    HANDLE hC = CreateThread(NULL, 0, spsc_consumer, &ac, 0, NULL);
    WaitForSingleObject(hP, INFINITE);
    WaitForSingleObject(hC, INFINITE);
    double dt = now_sec() - t0;
    CloseHandle(hP);
    CloseHandle(hC);
    *checksum = ac.sum;
    return (double)COUNT / dt / 1e6; /* M msg/s */
}

/* 5. Multi-threaded shared-memory + atomic workload across N threads */
struct MtWorkerArgs {
    int cpu;
    int tid;
    uint64_t iters;
    std::atomic<uint64_t> *shared_counters;
    volatile uint64_t *shared_table;
    uint64_t out;
};

static DWORD WINAPI mt_hash_worker(LPVOID p) {
    MtWorkerArgs *a = (MtWorkerArgs *)p;
    if (a->cpu >= 0) pin_cpu(a->cpu);
    uint64_t h = 0x517cc1b727220a95ULL ^ (uint64_t)(a->tid + 1) * 0x9e3779b97f4a7c15ULL;
    const uint32_t MASK = (1u << 14) - 1;
    for (uint64_t i = 0; i < a->iters; i++) {
        uint32_t idx = (uint32_t)(h & MASK);
        uint64_t v = a->shared_table[idx];
        a->shared_table[(idx + 7) & MASK] = v ^ h;
        compiler_barrier();
        if ((i & 31u) == 0) {
            a->shared_counters[(a->tid) & 15].fetch_add(1, std::memory_order_acq_rel);
        }
        h = (h * 2862933555777941757ULL + 3037000493ULL) ^ v;
    }
    a->out = h;
    return 0;
}

static double bench_mt_shared(const std::vector<int> &cpus, uint64_t iters_per_thread, uint64_t *checksum) {
    alignas(128) std::atomic<uint64_t> counters[16] = {};
    std::vector<uint64_t> table(1u << 14);
    for (size_t i = 0; i < table.size(); i++) table[i] = i + 1;

    size_t n = cpus.size();
    std::vector<MtWorkerArgs> args(n);
    std::vector<HANDLE> hs(n);
    double t0 = now_sec();
    for (size_t i = 0; i < n; i++) {
        args[i] = { cpus[i], (int)i, iters_per_thread, counters, table.data(), 0 };
        hs[i] = CreateThread(NULL, 0, mt_hash_worker, &args[i], 0, NULL);
    }
    WaitForMultipleObjects((DWORD)n, hs.data(), TRUE, INFINITE);
    double dt = now_sec() - t0;
    uint64_t acc = 0;
    for (size_t i = 0; i < n; i++) {
        CloseHandle(hs[i]);
        acc ^= args[i].out;
    }
    *checksum = acc;
    return ((double)n * (double)iters_per_thread) / dt / 1e6; /* M ops/s */
}

/* 6. Single-thread software SHA-256 compression (rotate/add/bitwise heavy) */
static inline uint32_t rotr32(uint32_t x, unsigned int n) {
    return (x >> n) | (x << (32u - n));
}

static double bench_sha256_sw(int cpu, uint64_t *checksum) {
    pin_cpu(cpu);
    static const uint32_t K[64] = {
        0x428a2f98u,0x71374491u,0xb5c0fbcfu,0xe9b5dba5u,0x3956c25bu,0x59f111f1u,0x923f82a4u,0xab1c5ed5u,
        0xd807aa98u,0x12835b01u,0x243185beu,0x550c7dc3u,0x72be5d74u,0x80deb1feu,0x9bdc06a7u,0xc19bf174u,
        0xe49b69c1u,0xefbe4786u,0x0fc19dc6u,0x240ca1ccu,0x2de92c6fu,0x4a7484aau,0x5cb0a9dcu,0x76f988dau,
        0x983e5152u,0xa831c66du,0xb00327c8u,0xbf597fc7u,0xc6e00bf3u,0xd5a79147u,0x06ca6351u,0x14292967u,
        0x27b70a85u,0x2e1b2138u,0x4d2c6dfcu,0x53380d13u,0x650a7354u,0x766a0abbu,0x81c2c92eu,0x92722c85u,
        0xa2bfe8a1u,0xa81a664bu,0xc24b8b70u,0xc76c51a3u,0xd192e819u,0xd6990624u,0xf40e3585u,0x106aa070u,
        0x19a4c116u,0x1e376c08u,0x2748774cu,0x34b0bcb5u,0x391c0cb3u,0x4ed8aa4au,0x5b9cca4fu,0x682e6ff3u,
        0x748f82eeu,0x78a5636fu,0x84c87814u,0x8cc70208u,0x90befffau,0xa4506cebu,0xbef9a3f7u,0xc67178f2u
    };
    uint32_t H[8] = {
        0x6a09e667u,0xbb67ae85u,0x3c6ef372u,0xa54ff53au,
        0x510e527fu,0x9b05688cu,0x1f83d9abu,0x5be0cd19u
    };
    uint32_t W[64];
    const uint64_t BLOCKS = 400000ULL; /* 25.6 MB hashed */
    double t0 = now_sec();
    for (uint64_t blk = 0; blk < BLOCKS; blk++) {
        for (int i = 0; i < 16; i++) W[i] = H[i & 7] ^ (uint32_t)(blk * 2654435761u + (uint32_t)i);
        for (int i = 16; i < 64; i++) {
            uint32_t s0 = rotr32(W[i-15], 7) ^ rotr32(W[i-15], 18) ^ (W[i-15] >> 3);
            uint32_t s1 = rotr32(W[i-2], 17) ^ rotr32(W[i-2], 19) ^ (W[i-2] >> 10);
            W[i] = W[i-16] + s0 + W[i-7] + s1;
        }
        uint32_t a=H[0], b=H[1], c=H[2], d=H[3], e=H[4], f=H[5], g=H[6], h=H[7];
        for (int i = 0; i < 64; i++) {
            uint32_t S1 = rotr32(e, 6) ^ rotr32(e, 11) ^ rotr32(e, 25);
            uint32_t ch = (e & f) ^ ((~e) & g);
            uint32_t t1 = h + S1 + ch + K[i] + W[i];
            uint32_t S0 = rotr32(a, 2) ^ rotr32(a, 13) ^ rotr32(a, 22);
            uint32_t maj = (a & b) ^ (a & c) ^ (b & c);
            uint32_t t2 = S0 + maj;
            h = g; g = f; f = e; e = d + t1;
            d = c; c = b; b = a; a = t1 + t2;
        }
        H[0]+=a; H[1]+=b; H[2]+=c; H[3]+=d; H[4]+=e; H[5]+=f; H[6]+=g; H[7]+=h;
    }
    double dt = now_sec() - t0;
    *checksum = ((uint64_t)H[0] << 32) | H[1];
    return ((double)BLOCKS * 64.0) / dt / (1024.0 * 1024.0); /* MB/s */
}

/* 7. Multi-threaded lock-free atomic CAS contention (4 P-cores: LSE vs LOCK CMPXCHG) */
struct CasWorkerArgs {
    int cpu;
    uint64_t iters;
    std::atomic<uint64_t> *target;
    uint64_t retries;
};

static DWORD WINAPI cas_worker(LPVOID p) {
    CasWorkerArgs *a = (CasWorkerArgs *)p;
    pin_cpu(a->cpu);
    uint64_t retries = 0;
    for (uint64_t i = 0; i < a->iters; i++) {
        uint64_t cur = a->target->load(std::memory_order_relaxed);
        while (!a->target->compare_exchange_weak(cur, cur + 1, std::memory_order_acq_rel, std::memory_order_relaxed)) {
            retries++;
            cpu_relax();
        }
    }
    a->retries = retries;
    return 0;
}

static double bench_mt_cas_4p(uint64_t *checksum) {
    static const int cpus[4] = {0, 7, 8, 9};
    alignas(128) std::atomic<uint64_t> target{0};
    const uint64_t ITERS = 1500000ULL;
    CasWorkerArgs args[4];
    HANDLE hs[4];
    double t0 = now_sec();
    for (int i = 0; i < 4; i++) {
        args[i] = { cpus[i], ITERS, &target, 0 };
        hs[i] = CreateThread(NULL, 0, cas_worker, &args[i], 0, NULL);
    }
    WaitForMultipleObjects(4, hs, TRUE, INFINITE);
    double dt = now_sec() - t0;
    for (int i = 0; i < 4; i++) CloseHandle(hs[i]);
    *checksum = target.load();
    return (4.0 * (double)ITERS) / dt / 1e6; /* M CAS/s */
}

int main(int argc, char **argv) {
    int restore_affinity = 0;
    for (int i = 1; i < argc; i++) {
        if (strcmp(argv[i], "--restore-affinity") == 0) restore_affinity = 1;
    }

    DWORD_PTR procMask = 0, sysMask = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask);
    if (restore_affinity && procMask != sysMask) {
        SetProcessAffinityMask(GetCurrentProcess(), sysMask);
        GetProcessAffinityMask(GetCurrentProcess(), &procMask, &sysMask);
    }

    printf("=== PRISM BENCH [%s] aff=0x%llx/0x%llx ===\n",
           ARCH_NAME, (unsigned long long)procMask, (unsigned long long)sysMask);
#if defined(__x86_64__) || defined(_M_X64)
    print_x64_cpuid();
#endif

    /* Warm up P-cluster & E-cluster so Windows PPM ramps to steady state */
    double clk_p_cold = measure_clock_ghz(7);
    double clk_p = measure_clock_ghz(7);
    double clk_e = measure_clock_ghz(1);
    printf("clock_probe_p7=%.3f GHz (cold=%.3f)  clock_probe_e1=%.3f GHz\n", clk_p, clk_p_cold, clk_e);

    uint64_t chk = 0;
    double r1 = bench_st_store_load(7, &chk);
    printf("st_store_load    : %8.2f Mops/s (chk=%016llx)\n", r1, (unsigned long long)chk);

    double r2 = bench_int_branch_flags(7, &chk);
    printf("int_branch_flags : %8.2f Melem/s (chk=%016llx)\n", r2, (unsigned long long)chk);

    double r3 = bench_fp32_gemm(7, &chk);
    printf("fp32_gemm_256    : %8.2f GFLOP/s (chk=%016llx)\n", r3, (unsigned long long)chk);

    double r7 = bench_sha256_sw(7, &chk);
    printf("sha256_sw        : %8.2f MB/s    (chk=%016llx)\n", r7, (unsigned long long)chk);

    double r4 = bench_mt_spsc(7, 8, &chk);
    printf("mt_spsc_2p       : %8.2f Mmsg/s  (chk=%016llx)\n", r4, (unsigned long long)chk);

    double r5 = bench_mt_shared({0, 7, 8, 9}, 25000000ULL, &chk);
    printf("mt_shared_4p     : %8.2f Mops/s  (chk=%016llx)\n", r5, (unsigned long long)chk);

    double r6 = bench_mt_shared({0, 1, 2, 3, 4, 5, 6, 7, 8, 9}, 15000000ULL, &chk);
    printf("mt_shared_10c    : %8.2f Mops/s  (chk=%016llx)\n", r6, (unsigned long long)chk);

    double r8 = bench_mt_cas_4p(&chk);
    printf("mt_cas_4p        : %8.2f MCAS/s  (chk=%016llx)\n", r8, (unsigned long long)chk);

    return 0;
}
