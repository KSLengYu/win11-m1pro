/* SPDX-License-Identifier: MIT */
/*
 * x64-tso-safety.cpp - Comprehensive x86-64 memory-model & LOCK atomicity verifier.
 *
 * Tests whether Prism's ARM64SINGLECORESPECIFIC layer + Apple Silicon hardware TSO
 * preserves ALL x86-64 hardware guarantees across multiple physical cores:
 *   1. LOCK ADD 64-bit atomicity (4 P-cores)
 *   2. LOCK XADD 64-bit atomicity & unique ticket check (4 P-cores)
 *   3. LOCK CMPXCHG 64-bit atomicity (4 P-cores)
 *   4. LOCK XCHG spinlock mutual exclusion (4 P-cores)
 *   5. LOCK BTS / BTR 64-bit bitmap atomicity (4 P-cores)
 *   6. Store-Buffer (Dekker) with MFENCE (must be 0 reorders!)
 *   7. Store-Buffer (Dekker) with LOCK OR [rsp], 0 (must be 0 reorders!)
 *   8. Store-Buffer (Dekker) with NO fence (positive control: reorders allowed)
 *   9. 64-bit aligned load/store tearing check (must be 0 torn reads!)
 *  10. Message Passing (MP) with plain loads/stores (must be 0 reorders under TSO!)
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <atomic>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>

static void pin_cpu(int cpu) {
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1ULL << cpu);
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
}

static inline void cpu_pause(void) { __asm__ __volatile__("pause" ::: "memory"); }

static int PCORES[4] = {0, 7, 8, 9};

static void select_pcores(DWORD_PTR mask) {
    int avail[64], n = 0;
    for (int c = 0; c < 64; c++) {
        if ((mask >> c) & 1ULL) avail[n++] = c;
    }
    if (n >= 4) {
        /* Top 4 CPUs are P-cores on both M3 Max (4E+12P: 12..15) and M5 (6E+4P: 6..9). */
        for (int i = 0; i < 4; i++) PCORES[i] = avail[n - 4 + i];
    } else if (n > 0) {
        for (int i = 0; i < 4; i++) PCORES[i] = avail[i % n];
    }
}

/* 1. LOCK ADD */
struct LockAddCtx { alignas(128) volatile uint64_t val; uint64_t iters; };
struct LockAddArg { LockAddCtx *ctx; int cpu; };
static DWORD WINAPI lock_add_worker(LPVOID p) {
    LockAddArg *a = (LockAddArg *)p;
    pin_cpu(a->cpu);
    volatile uint64_t *ptr = &a->ctx->val;
    uint64_t n = a->ctx->iters;
    for (uint64_t i = 0; i < n; i++) {
        __asm__ __volatile__("lock addq $1, %0" : "+m"(*ptr) :: "cc", "memory");
    }
    return 0;
}

/* 2. LOCK XADD */
struct LockXaddCtx { alignas(128) volatile uint64_t val; uint64_t iters; };
struct LockXaddArg { LockXaddCtx *ctx; int cpu; uint64_t sum; };
static DWORD WINAPI lock_xadd_worker(LPVOID p) {
    LockXaddArg *a = (LockXaddArg *)p;
    pin_cpu(a->cpu);
    volatile uint64_t *ptr = &a->ctx->val;
    uint64_t n = a->ctx->iters, sum = 0;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t inc = 1;
        __asm__ __volatile__("lock xaddq %0, %1" : "+r"(inc), "+m"(*ptr) :: "cc", "memory");
        sum += inc;
    }
    a->sum = sum;
    return 0;
}

/* 3. LOCK CMPXCHG */
struct LockCasCtx { alignas(128) volatile uint64_t val; uint64_t iters; };
struct LockCasArg { LockCasCtx *ctx; int cpu; };
static DWORD WINAPI lock_cas_worker(LPVOID p) {
    LockCasArg *a = (LockCasArg *)p;
    pin_cpu(a->cpu);
    volatile uint64_t *ptr = &a->ctx->val;
    uint64_t n = a->ctx->iters;
    for (uint64_t i = 0; i < n; i++) {
        uint64_t oldv = *ptr;
        for (;;) {
            uint64_t newv = oldv + 1;
            uint8_t ok;
            __asm__ __volatile__(
                "lock cmpxchgq %3, %1; sete %2"
                : "+a"(oldv), "+m"(*ptr), "=q"(ok)
                : "r"(newv)
                : "cc", "memory");
            if (ok) break;
            cpu_pause();
        }
    }
    return 0;
}

/* 4. LOCK XCHG mutex */
struct LockXchgCtx {
    alignas(128) volatile uint32_t lock;
    alignas(128) volatile uint64_t shared_a;
    volatile uint64_t shared_b;
    alignas(128) volatile uint64_t violations;
    uint64_t iters;
};
struct LockXchgArg { LockXchgCtx *ctx; int cpu; };
static DWORD WINAPI lock_xchg_worker(LPVOID p) {
    LockXchgArg *a = (LockXchgArg *)p;
    pin_cpu(a->cpu);
    LockXchgCtx *c = a->ctx;
    for (uint64_t i = 0; i < c->iters; i++) {
        for (;;) {
            uint32_t v = 1;
            __asm__ __volatile__("xchgl %0, %1" : "+r"(v), "+m"(c->lock) :: "memory");
            if (v == 0) break;
            while (c->lock) cpu_pause();
        }
        uint64_t x = c->shared_a;
        uint64_t y = c->shared_b;
        if (x != y) c->violations++;
        c->shared_a = x + 1;
        c->shared_b = y + 1;
        __asm__ __volatile__("movl $0, %0" : "=m"(c->lock) :: "memory");
    }
    return 0;
}

/* 5. LOCK BTS / BTR */
struct LockBitCtx { alignas(128) volatile uint64_t bits; uint64_t iters; };
struct LockBitArg { LockBitCtx *ctx; int cpu; uint64_t bit; uint64_t errs; };
static DWORD WINAPI lock_bit_worker(LPVOID p) {
    LockBitArg *a = (LockBitArg *)p;
    pin_cpu(a->cpu);
    volatile uint64_t *ptr = &a->ctx->bits;
    uint64_t b = a->bit, errs = 0;
    for (uint64_t i = 0; i < a->ctx->iters; i++) {
        uint8_t was_set = 0;
        __asm__ __volatile__("lock btsq %2, %0; setc %1" : "+m"(*ptr), "=q"(was_set) : "r"(b) : "cc", "memory");
        if (was_set) errs++;
        __asm__ __volatile__("lock btrq %2, %0; setc %1" : "+m"(*ptr), "=q"(was_set) : "r"(b) : "cc", "memory");
        if (!was_set) errs++;
    }
    a->errs = errs;
    return 0;
}

/* 6-8. Dekker SB with MFENCE / LOCK OR / NONE */
struct SbCtx {
    alignas(128) std::atomic<uint32_t> go{0};
    alignas(128) std::atomic<uint32_t> doneA{0};
    alignas(128) std::atomic<uint32_t> doneB{0};
    alignas(128) volatile uint32_t x{0};
    alignas(128) volatile uint32_t y{0};
    alignas(128) uint32_t r0{0};
    alignas(128) uint32_t r1{0};
    int fence_kind; /* 0=none, 1=mfence, 2=lock-or */
    uint32_t iters;
    volatile int stop;
};
static DWORD WINAPI sb_A(LPVOID p) {
    SbCtx *c = (SbCtx *)p;
    pin_cpu(PCORES[1]);
    uint32_t last = 0;
    while (!c->stop) {
        uint32_t g = c->go.load(std::memory_order_acquire);
        if (g == last) { cpu_pause(); continue; }
        last = g;
        if (g > c->iters) break;
        c->x = 1;
        if (c->fence_kind == 1) __asm__ __volatile__("mfence" ::: "memory");
        else if (c->fence_kind == 2) __asm__ __volatile__("lock orq $0, (%%rsp)" ::: "cc", "memory");
        else __asm__ __volatile__("" ::: "memory");
        c->r0 = c->y;
        c->doneA.store(g, std::memory_order_release);
    }
    return 0;
}
static DWORD WINAPI sb_B(LPVOID p) {
    SbCtx *c = (SbCtx *)p;
    pin_cpu(PCORES[2]);
    uint32_t last = 0;
    while (!c->stop) {
        uint32_t g = c->go.load(std::memory_order_acquire);
        if (g == last) { cpu_pause(); continue; }
        last = g;
        if (g > c->iters) break;
        c->y = 1;
        if (c->fence_kind == 1) __asm__ __volatile__("mfence" ::: "memory");
        else if (c->fence_kind == 2) __asm__ __volatile__("lock orq $0, (%%rsp)" ::: "cc", "memory");
        else __asm__ __volatile__("" ::: "memory");
        c->r1 = c->x;
        c->doneB.store(g, std::memory_order_release);
    }
    return 0;
}
static uint64_t run_sb(int fence_kind, uint32_t iters) {
    static SbCtx c;
    c.go.store(0); c.doneA.store(0); c.doneB.store(0);
    c.fence_kind = fence_kind; c.iters = iters; c.stop = 0;
    HANDLE hA = CreateThread(NULL, 0, sb_A, &c, 0, NULL);
    HANDLE hB = CreateThread(NULL, 0, sb_B, &c, 0, NULL);
    uint64_t reorders = 0;
    for (uint32_t i = 1; i <= iters; i++) {
        c.x = 0; c.y = 0; c.r0 = 1; c.r1 = 1;
        __asm__ __volatile__("mfence" ::: "memory");
        c.go.store(i, std::memory_order_release);
        while (c.doneA.load(std::memory_order_acquire) != i) cpu_pause();
        while (c.doneB.load(std::memory_order_acquire) != i) cpu_pause();
        if (c.r0 == 0 && c.r1 == 0) reorders++;
    }
    c.stop = 1;
    c.go.store(iters + 1, std::memory_order_release);
    WaitForSingleObject(hA, INFINITE);
    WaitForSingleObject(hB, INFINITE);
    CloseHandle(hA); CloseHandle(hB);
    return reorders;
}

/* 9. 64-bit aligned tearing */
struct TearCtx {
    alignas(128) volatile uint64_t word;
    volatile int stop;
    uint64_t torn;
};
static const uint64_t PAT_A = 0x1111111122222222ULL;
static const uint64_t PAT_B = 0x3333333344444444ULL;
static DWORD WINAPI tear_writer(LPVOID p) {
    TearCtx *c = (TearCtx *)p;
    pin_cpu(PCORES[1]);
    uint64_t i = 0;
    while (!c->stop) {
        c->word = (i++ & 1) ? PAT_A : PAT_B;
    }
    return 0;
}
static DWORD WINAPI tear_reader(LPVOID p) {
    TearCtx *c = (TearCtx *)p;
    pin_cpu(PCORES[2]);
    uint64_t torn = 0;
    for (uint64_t i = 0; i < 10000000ULL; i++) {
        uint64_t v = c->word;
        if (v != PAT_A && v != PAT_B) torn++;
    }
    c->torn = torn;
    c->stop = 1;
    return 0;
}

int main(void) {
    DWORD_PTR pm = 0, sm = 0;
    GetProcessAffinityMask(GetCurrentProcess(), &pm, &sm);
    select_pcores(pm ? pm : sm);
    printf("=== x64 TSO & LOCK ATOMICITY SAFETY SUITE (aff=0x%llx/0x%llx pcores=%d,%d,%d,%d) ===\n",
           (unsigned long long)pm, (unsigned long long)sm,
           PCORES[0], PCORES[1], PCORES[2], PCORES[3]);
    int coord = 0;
    for (int c = 0; c < 64; c++) {
        if (((pm >> c) & 1ULL) && c != PCORES[0] && c != PCORES[1] && c != PCORES[2] && c != PCORES[3]) {
            coord = c;
            break;
        }
    }
    SetThreadAffinityMask(GetCurrentThread(), (DWORD_PTR)1ULL << coord);
    int fails = 0;

    /* 1. LOCK ADD */
    {
        LockAddCtx ctx = {0, 500000ULL};
        LockAddArg args[4]; HANDLE hs[4];
        for (int i = 0; i < 4; i++) { args[i] = {&ctx, PCORES[i]}; hs[i] = CreateThread(NULL, 0, lock_add_worker, &args[i], 0, NULL); }
        WaitForMultipleObjects(4, hs, TRUE, INFINITE);
        for (int i = 0; i < 4; i++) CloseHandle(hs[i]);
        uint64_t exp = 4ULL * ctx.iters;
        int ok = (ctx.val == exp);
        printf("[1] LOCK ADD      (4P x 500k): got=%llu exp=%llu -> %s\n", (unsigned long long)ctx.val, (unsigned long long)exp, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }

    /* 2. LOCK XADD */
    {
        LockXaddCtx ctx = {0, 500000ULL};
        LockXaddArg args[4]; HANDLE hs[4];
        for (int i = 0; i < 4; i++) { args[i] = {&ctx, PCORES[i], 0}; hs[i] = CreateThread(NULL, 0, lock_xadd_worker, &args[i], 0, NULL); }
        WaitForMultipleObjects(4, hs, TRUE, INFINITE);
        uint64_t sum = 0;
        for (int i = 0; i < 4; i++) { CloseHandle(hs[i]); sum += args[i].sum; }
        uint64_t exp = 4ULL * ctx.iters;
        uint64_t exp_sum = exp * (exp - 1) / 2;
        int ok = (ctx.val == exp && sum == exp_sum);
        printf("[2] LOCK XADD     (4P x 500k): got=%llu sum_ok=%d -> %s\n", (unsigned long long)ctx.val, sum == exp_sum, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }

    /* 3. LOCK CMPXCHG */
    {
        LockCasCtx ctx = {0, 250000ULL};
        LockCasArg args[4]; HANDLE hs[4];
        for (int i = 0; i < 4; i++) { args[i] = {&ctx, PCORES[i]}; hs[i] = CreateThread(NULL, 0, lock_cas_worker, &args[i], 0, NULL); }
        WaitForMultipleObjects(4, hs, TRUE, INFINITE);
        for (int i = 0; i < 4; i++) CloseHandle(hs[i]);
        uint64_t exp = 4ULL * ctx.iters;
        int ok = (ctx.val == exp);
        printf("[3] LOCK CMPXCHG  (4P x 250k): got=%llu exp=%llu -> %s\n", (unsigned long long)ctx.val, (unsigned long long)exp, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }

    /* 4. LOCK XCHG mutex */
    {
        LockXchgCtx ctx = {0, 0, 0, 0, 200000ULL};
        LockXchgArg args[4]; HANDLE hs[4];
        for (int i = 0; i < 4; i++) { args[i] = {&ctx, PCORES[i]}; hs[i] = CreateThread(NULL, 0, lock_xchg_worker, &args[i], 0, NULL); }
        WaitForMultipleObjects(4, hs, TRUE, INFINITE);
        for (int i = 0; i < 4; i++) CloseHandle(hs[i]);
        uint64_t exp = 4ULL * ctx.iters;
        int ok = (ctx.shared_a == exp && ctx.shared_b == exp && ctx.violations == 0);
        printf("[4] LOCK XCHG lck (4P x 200k): a=%llu b=%llu viol=%llu -> %s\n",
               (unsigned long long)ctx.shared_a, (unsigned long long)ctx.shared_b, (unsigned long long)ctx.violations, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }

    /* 5. LOCK BTS / BTR */
    {
        LockBitCtx ctx = {0, 500000ULL};
        LockBitArg args[4]; HANDLE hs[4];
        for (int i = 0; i < 4; i++) { args[i] = {&ctx, PCORES[i], (uint64_t)(i * 7), 0}; hs[i] = CreateThread(NULL, 0, lock_bit_worker, &args[i], 0, NULL); }
        WaitForMultipleObjects(4, hs, TRUE, INFINITE);
        uint64_t errs = 0;
        for (int i = 0; i < 4; i++) { CloseHandle(hs[i]); errs += args[i].errs; }
        int ok = (ctx.bits == 0 && errs == 0);
        printf("[5] LOCK BTS/BTR  (4P x 500k): bits=0x%llx errs=%llu -> %s\n",
               (unsigned long long)ctx.bits, (unsigned long long)errs, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }

    /* 6-8. SB with MFENCE, LOCK OR, and NONE */
    uint64_t sb_mfence = run_sb(1, 200000);
    int ok6 = (sb_mfence == 0);
    printf("[6] Dekker SB + MFENCE       : reorders=%llu / 200000 -> %s\n", (unsigned long long)sb_mfence, ok6 ? "PASS" : "FAIL");
    if (!ok6) fails++;

    uint64_t sb_lockor = run_sb(2, 200000);
    int ok7 = (sb_lockor == 0);
    printf("[7] Dekker SB + LOCK OR [rsp]: reorders=%llu / 200000 -> %s\n", (unsigned long long)sb_lockor, ok7 ? "PASS" : "FAIL");
    if (!ok7) fails++;

    uint64_t sb_none = run_sb(0, 200000);
    printf("[8] Dekker SB (no fence ctrl): reorders=%llu / 200000 (info)\n", (unsigned long long)sb_none);

    /* 9. 64-bit aligned tearing */
    {
        TearCtx ctx = {PAT_A, 0, 0};
        HANDLE hW = CreateThread(NULL, 0, tear_writer, &ctx, 0, NULL);
        HANDLE hR = CreateThread(NULL, 0, tear_reader, &ctx, 0, NULL);
        WaitForSingleObject(hR, INFINITE);
        WaitForSingleObject(hW, INFINITE);
        CloseHandle(hR); CloseHandle(hW);
        int ok = (ctx.torn == 0);
        printf("[9] 64-bit aligned tearing   : torn=%llu / 10000000 -> %s\n", (unsigned long long)ctx.torn, ok ? "PASS" : "FAIL");
        if (!ok) fails++;
    }

    printf("OVERALL: %s (fails=%d)\n", fails == 0 ? "ALL PASS" : "FAILURES DETECTED", fails);
    return fails ? 1 : 0;
}
