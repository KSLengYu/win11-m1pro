/* SPDX-License-Identifier: MIT */
/*
 * The kernel below the real driver, for the QEMU paging replay. Only kernel
 * services live here: memory is identity mapped (MMU off, PA == VA), one
 * thread, no interrupts. Every import the linked driver names is defined
 * either with a bounded local implementation or as a trap that fails the run
 * loudly (kx_trap), so an unexpected kernel call can never pass silently.
 *
 * The registry is an in-memory table: the replay reads back what the driver
 * persisted (the failure record, the counters, the DDI journal) and checks
 * that no write happened while DeviceLock was held (APCs disabled).
 */
#include "replay.h"

/* ---- console, files, exit (UART + semihosting) ---------------------------- */

void kx_say(const char *s)
{
    while (*s)
        *(volatile ULONG *)0x09000000 = (UCHAR)*s++;
}

void kx_hex(uint64_t v, int digits)
{
    char b[17];
    for (int i = digits - 1; i >= 0; i--, v >>= 4)
        b[i] = "0123456789abcdef"[v & 15];
    b[digits] = 0;
    kx_say(b);
}

void kx_dec(uint64_t v)
{
    char b[24];
    int n = 23;
    b[n] = 0;
    do {
        b[--n] = (char)('0' + v % 10);
        v /= 10;
    } while (v != 0 && n > 0);
    kx_say(&b[n]);
}

static uint64_t kx_semihost(uint64_t op, uint64_t arg)
{
    register uint64_t x0 __asm__("x0") = op;
    register uint64_t x1 __asm__("x1") = arg;
    __asm__ volatile("hlt #0xf000" : "+r"(x0) : "r"(x1) : "memory");
    return x0;
}

int kx_write_file(const char *name, const void *data, size_t size)
{
    size_t len = 0;
    while (name[len])
        len++;
    uint64_t open_block[3] = {(uint64_t)name, 5u /* "wb" */, len};
    int64_t fd = (int64_t)kx_semihost(0x01, (uint64_t)open_block);
    if (fd < 0)
        return -1;
    uint64_t write_block[3] = {(uint64_t)fd, (uint64_t)data, size};
    uint64_t left = kx_semihost(0x05, (uint64_t)write_block);
    uint64_t close_block[1] = {(uint64_t)fd};
    (void)kx_semihost(0x02, (uint64_t)close_block);
    return left == 0 ? 0 : -1;
}

__declspec(noreturn) void kx_exit(int code)
{
    uint64_t block[2] = {0x20026, (uint64_t)code};
    (void)kx_semihost(0x20, (uint64_t)block);
    for (;;) {
    }
}

void AgxwReplayException(uint64_t vector, uint64_t esr, uint64_t far, uint64_t elr,
                         uint64_t lr)
{
    kx_say("\nEXCEPTION vector=");
    kx_hex(vector, 2);
    kx_say(" esr=");
    kx_hex(esr, 16);
    kx_say(" far=");
    kx_hex(far, 16);
    kx_say(" elr=");
    kx_hex(elr, 16);
    kx_say(" lr=");
    kx_hex(lr, 16);
    kx_say("\nRESULT FAIL exception\n");
    kx_exit(3);
}

static void kx_trap(const char *name)
{
    kx_say("\nUNEXPECTED KERNEL CALL ");
    kx_say(name);
    kx_say("\nRESULT FAIL unexpected-import\n");
    kx_exit(4);
}

/* The same, for driver functions the replay stands in for but never expects to run (replay.c). */
void kx_unexpected(const char *name)
{
    kx_say("\nUNEXPECTED DRIVER CALL ");
    kx_say(name);
    kx_say("\nRESULT FAIL unexpected-call\n");
    kx_exit(4);
}

/* ---- C runtime ------------------------------------------------------------ */

void *memset(void *p, int c, size_t n)
{
    UCHAR *b = p;
    while (n--)
        *b++ = (UCHAR)c;
    return p;
}

void *memcpy(void *d, const void *s, size_t n)
{
    UCHAR *a = d;
    const UCHAR *b = s;
    while (n--)
        *a++ = *b++;
    return d;
}

void *memmove(void *d, const void *s, size_t n)
{
    UCHAR *a = d;
    const UCHAR *b = s;
    if (a < b) {
        while (n--)
            *a++ = *b++;
    } else {
        while (n--)
            a[n] = b[n];
    }
    return d;
}

int memcmp(const void *x, const void *y, size_t n)
{
    const UCHAR *a = x, *b = y;
    for (; n; n--, a++, b++)
        if (*a != *b)
            return *a < *b ? -1 : 1;
    return 0;
}

size_t strlen(const char *s)
{
    const volatile char *p = s;
    size_t n = 0;
    while (p[n])
        n++;
    return n;
}

void *memchr(const void *p, int c, size_t n)
{
    const UCHAR *b = p;
    for (; n; n--, b++)
        if (*b == (UCHAR)c)
            return (void *)b;
    return NULL;
}

EXCEPTION_DISPOSITION __C_specific_handler(struct _EXCEPTION_RECORD *a, void *b,
                                           struct _CONTEXT *c,
                                           struct _DISPATCHER_CONTEXT *d)
{
    (void)a, (void)b, (void)c, (void)d;
    kx_trap("__C_specific_handler");
    return ExceptionContinueSearch;
}

/* ---- memory: one bump heap, identity mapped ------------------------------- */

#define KX_HEAP_BASE 0x50000000ull
#define KX_HEAP_END 0xbf000000ull
static uint64_t kx_heap = KX_HEAP_BASE;
ULONG kx_pool_allocations;
int kx_fail_contiguous; /* > 0: fail the next N contiguous allocations */

static void *kx_alloc(SIZE_T size, SIZE_T align)
{
    uint64_t p = (kx_heap + align - 1u) & ~(uint64_t)(align - 1u);
    if (size > KX_HEAP_END - p)
        return NULL;
    kx_heap = p + size;
    memset((void *)p, 0, size);
    return (void *)p;
}

void *kx_alloc_pages(SIZE_T size)
{
    return kx_alloc((size + 0xfffu) & ~(SIZE_T)0xfffu, 0x4000);
}

static PVOID kx_ExAllocatePool2(POOL_FLAGS flags, SIZE_T size, ULONG tag)
{
    (void)flags, (void)tag;
    kx_pool_allocations++;
    return kx_alloc(size == 0 ? 1 : size, 16);
}
static VOID kx_ExFreePoolWithTag(PVOID p, ULONG tag) { (void)p, (void)tag; }

static PVOID kx_MmAllocateContiguousMemorySpecifyCache(SIZE_T size, PHYSICAL_ADDRESS lo,
                                                       PHYSICAL_ADDRESS hi,
                                                       PHYSICAL_ADDRESS boundary,
                                                       MEMORY_CACHING_TYPE cache)
{
    uint64_t b = (uint64_t)boundary.QuadPart;
    uint64_t p;
    (void)lo, (void)hi, (void)cache;
    if (kx_fail_contiguous > 0) {
        kx_fail_contiguous--;
        return NULL;
    }
    size = (size + 0xfffu) & ~(SIZE_T)0xfffu;
    /* Honour the boundary: the run must not cross a multiple of it. */
    p = (kx_heap + 0xfffu) & ~(uint64_t)0xfffu;
    if (b != 0 && size <= b && p / b != (p + size - 1u) / b)
        p = (p + b - 1u) & ~(b - 1u);
    kx_heap = p;
    return kx_alloc(size, 0x1000);
}
static PVOID kx_MmAllocateContiguousMemorySpecifyCacheNode(SIZE_T size, PHYSICAL_ADDRESS lo,
                                                           PHYSICAL_ADDRESS hi,
                                                           PHYSICAL_ADDRESS boundary,
                                                           MEMORY_CACHING_TYPE cache,
                                                           ULONG node)
{
    (void)node;
    return kx_MmAllocateContiguousMemorySpecifyCache(size, lo, hi, boundary, cache);
}
static VOID kx_MmFreeContiguousMemory(PVOID p) { (void)p; }
static VOID kx_MmFreeContiguousMemorySpecifyCache(PVOID p, SIZE_T s, MEMORY_CACHING_TYPE c)
{
    (void)p, (void)s, (void)c;
}
static PHYSICAL_ADDRESS kx_MmGetPhysicalAddress(PVOID va)
{
    PHYSICAL_ADDRESS pa;
    pa.QuadPart = (LONGLONG)(ULONG_PTR)va;
    return pa;
}
static PVOID kx_MmMapIoSpaceEx(PHYSICAL_ADDRESS pa, SIZE_T size, ULONG protect)
{
    (void)size, (void)protect;
    return (PVOID)(ULONG_PTR)pa.QuadPart;
}
static VOID kx_MmUnmapIoSpace(PVOID va, SIZE_T size) { (void)va, (void)size; }
static PVOID kx_MmAllocateMappingAddress(SIZE_T size, ULONG tag)
{
    (void)tag;
    return kx_alloc((size + 0xfffu) & ~(SIZE_T)0xfffu, 0x4000);
}
static VOID kx_MmFreeMappingAddress(PVOID va, ULONG tag) { (void)va, (void)tag; }

/* An MDL maps only if its pages are physically contiguous: identity mapping
 * cannot gather scattered pages into one VA. Nothing the replay drives needs
 * a scattered gather; a request for one returns NULL (allocation failure). */
static PVOID kx_map_mdl(PMDL mdl)
{
    PPFN_NUMBER pfn = MmGetMdlPfnArray(mdl);
    ULONG pages = ADDRESS_AND_SIZE_TO_SPAN_PAGES(MmGetMdlVirtualAddress(mdl),
                                                  MmGetMdlByteCount(mdl));
    for (ULONG i = 1; i < pages; i++)
        if (pfn[i] != pfn[0] + i)
            return NULL;
    return (PVOID)(ULONG_PTR)((pfn[0] << 12) + MmGetMdlByteOffset(mdl));
}
static PVOID kx_MmMapLockedPagesSpecifyCache(PMDL mdl, KPROCESSOR_MODE mode,
                                             MEMORY_CACHING_TYPE cache, PVOID base,
                                             ULONG bug, ULONG prio)
{
    (void)mode, (void)cache, (void)base, (void)bug, (void)prio;
    return kx_map_mdl(mdl);
}
static PVOID kx_MmMapLockedPagesWithReservedMapping(PVOID va, ULONG tag, PMDL mdl,
                                                    MEMORY_CACHING_TYPE cache)
{
    (void)va, (void)tag, (void)cache;
    return kx_map_mdl(mdl);
}
static VOID kx_MmUnmapLockedPages(PVOID va, PMDL mdl) { (void)va, (void)mdl; }
static VOID kx_MmUnmapReservedMapping(PVOID va, ULONG tag, PMDL mdl)
{
    (void)va, (void)tag, (void)mdl;
}
static NTSTATUS kx_MmCopyMemory(PVOID dst, MM_COPY_ADDRESS src, SIZE_T n, ULONG flags,
                                PSIZE_T copied)
{
    (void)flags;
    memcpy(dst, (void *)(ULONG_PTR)src.PhysicalAddress.QuadPart, n);
    *copied = n;
    return STATUS_SUCCESS;
}
static PPHYSICAL_MEMORY_RANGE kx_MmGetPhysicalMemoryRanges(void)
{
    PPHYSICAL_MEMORY_RANGE r = kx_alloc(3 * sizeof(*r), 16);
    if (r != NULL) {
        r[0].BaseAddress.QuadPart = 0x40000000;
        r[0].NumberOfBytes.QuadPart = 0x80000000;
    }
    return r;
}

/* ---- time ------------------------------------------------------------------ */

KUSER_SHARED_DATA ki_user_shared_data;
static ULONG64 kx_ticks;
static void kx_advance(ULONG64 ticks)
{
    kx_ticks += ticks;
    *(volatile ULONG64 *)((PUCHAR)&ki_user_shared_data + 8) = kx_ticks;
}
static LARGE_INTEGER kx_KeQueryPerformanceCounter(PLARGE_INTEGER freq)
{
    LARGE_INTEGER v;
    kx_advance(10);
    if (freq != NULL)
        freq->QuadPart = 10000000;
    v.QuadPart = (LONGLONG)kx_ticks;
    return v;
}
ULONG64 KeQueryInterruptTimePrecise(PULONG64 qpc)
{
    kx_advance(10);
    if (qpc != NULL)
        *qpc = kx_ticks;
    return kx_ticks;
}
static NTSTATUS kx_KeDelayExecutionThread(KPROCESSOR_MODE m, BOOLEAN a, PLARGE_INTEGER t)
{
    (void)m, (void)a;
    kx_advance(t != NULL && t->QuadPart < 0 ? (ULONG64)-t->QuadPart : 10000);
    return STATUS_SUCCESS;
}
static VOID kx_KeStallExecutionProcessor(ULONG us) { kx_advance((ULONG64)us * 10u); }
void kx_clock_advance(uint64_t ticks) { kx_advance(ticks); }
uint64_t kx_clock_now(void) { return kx_ticks; }

/* ---- IRQL, locks, critical regions ---------------------------------------- */

KIRQL kx_irql;
LONG kx_critical;
LONG kx_pushlocks_held;
static KIRQL kx_KeGetCurrentIrql(void) { return kx_irql; }
static BOOLEAN kx_KeAreApcsDisabled(void) { return kx_critical > 0 || kx_irql >= APC_LEVEL; }
static VOID kx_KeEnterCriticalRegion(void) { kx_critical++; }
static VOID kx_KeLeaveCriticalRegion(void)
{
    if (--kx_critical < 0)
        kx_trap("KeLeaveCriticalRegion underflow");
}
VOID ExInitializePushLock(PEX_PUSH_LOCK lock) { *(ULONG_PTR *)lock = 0; }
static VOID kx_push_acquire(PEX_PUSH_LOCK lock)
{
    if (*(volatile ULONG_PTR *)lock != 0)
        kx_trap("push lock recursion (deadlock)");
    *(volatile ULONG_PTR *)lock = 1;
    kx_pushlocks_held++;
    kx_advance(10000); /* 1 ms of interrupt time per lock round trip */
}
static VOID kx_push_release(PEX_PUSH_LOCK lock)
{
    if (*(volatile ULONG_PTR *)lock == 0)
        kx_trap("push lock release unowned");
    *(volatile ULONG_PTR *)lock = 0;
    kx_pushlocks_held--;
}
static VOID kx_ExAcquirePushLockExclusiveEx(PEX_PUSH_LOCK l, ULONG f) { (void)f; kx_push_acquire(l); }
static VOID kx_ExReleasePushLockExclusiveEx(PEX_PUSH_LOCK l, ULONG f) { (void)f; kx_push_release(l); }
static VOID kx_ExAcquirePushLockSharedEx(PEX_PUSH_LOCK l, ULONG f) { (void)f; kx_push_acquire(l); }
static VOID kx_ExReleasePushLockSharedEx(PEX_PUSH_LOCK l, ULONG f) { (void)f; kx_push_release(l); }
static VOID kx_KeInitializeSpinLock(PKSPIN_LOCK l) { *l = 0; }
static KIRQL kx_KeAcquireSpinLockRaiseToDpc(PKSPIN_LOCK l)
{
    KIRQL old = kx_irql;
    if (*l != 0)
        kx_trap("spin lock recursion");
    *l = 1;
    kx_irql = DISPATCH_LEVEL;
    return old;
}
static VOID kx_KeReleaseSpinLock(PKSPIN_LOCK l, KIRQL old)
{
    *l = 0;
    kx_irql = old;
}
static VOID kx_ExAcquireFastMutex(PFAST_MUTEX m) { (void)m; }
static VOID kx_ExReleaseFastMutex(PFAST_MUTEX m) { (void)m; }
static BOOLEAN kx_ExTryToAcquireFastMutex(PFAST_MUTEX m) { (void)m; return TRUE; }
static VOID kx_ExInitializeRundownProtection(PEX_RUNDOWN_REF r) { r->Count = 0; }
static VOID kx_ExReInitializeRundownProtection(PEX_RUNDOWN_REF r) { r->Count = 0; }
static BOOLEAN kx_ExAcquireRundownProtection(PEX_RUNDOWN_REF r) { (void)r; return TRUE; }
static VOID kx_ExReleaseRundownProtection(PEX_RUNDOWN_REF r) { (void)r; }
static VOID kx_ExWaitForRundownProtectionRelease(PEX_RUNDOWN_REF r) { (void)r; }

/* ---- events, DPCs, timers, work items -------------------------------------- */

static VOID kx_KeInitializeEvent(PRKEVENT e, EVENT_TYPE t, BOOLEAN s)
{
    memset(e, 0, sizeof(*e));
    e->Header.Type = (UCHAR)t;
    e->Header.SignalState = s ? 1 : 0;
}
static LONG kx_KeSetEvent(PRKEVENT e, KPRIORITY p, BOOLEAN w)
{
    (void)p, (void)w;
    LONG old = e->Header.SignalState;
    e->Header.SignalState = 1;
    return old;
}
static LONG kx_KeReadStateEvent(PRKEVENT e) { return e->Header.SignalState; }
static NTSTATUS kx_KeWaitForSingleObject(PVOID o, KWAIT_REASON r, KPROCESSOR_MODE m,
                                         BOOLEAN a, PLARGE_INTEGER t)
{
    (void)r, (void)m, (void)a;
    PRKEVENT e = (PRKEVENT)o;
    if (e->Header.SignalState != 0) {
        if (e->Header.Type == SynchronizationEvent)
            e->Header.SignalState = 0;
        return STATUS_SUCCESS;
    }
    if (t != NULL) {
        kx_advance(t->QuadPart < 0 ? (ULONG64)-t->QuadPart : 10000);
        return STATUS_TIMEOUT;
    }
    kx_trap("KeWaitForSingleObject would block forever");
    return STATUS_UNSUCCESSFUL;
}
static VOID kx_KeInitializeDpc(PRKDPC d, PKDEFERRED_ROUTINE r, PVOID c)
{
    memset(d, 0, sizeof(*d));
    d->DeferredRoutine = r;
    d->DeferredContext = c;
}
static BOOLEAN kx_KeInsertQueueDpc(PRKDPC d, PVOID a, PVOID b) { (void)d, (void)a, (void)b; return TRUE; }
static BOOLEAN kx_KeRemoveQueueDpc(PRKDPC d) { (void)d; return FALSE; }
static VOID kx_KeFlushQueuedDpcs(void) {}
static VOID kx_KeInitializeTimerEx(PKTIMER t, TIMER_TYPE y) { (void)y; memset(t, 0, sizeof(*t)); }
static BOOLEAN kx_KeSetTimer(PKTIMER t, LARGE_INTEGER d, PKDPC p) { (void)t, (void)d, (void)p; return FALSE; }
static BOOLEAN kx_KeCancelTimer(PKTIMER t) { (void)t; return FALSE; }
static PEX_TIMER kx_ExAllocateTimer(PEXT_CALLBACK c, PVOID x, ULONG a)
{
    (void)c, (void)x, (void)a;
    return (PEX_TIMER)kx_alloc(64, 16);
}
static BOOLEAN kx_ExSetTimer(PEX_TIMER t, LONGLONG d, LONGLONG p, PEXT_SET_PARAMETERS s)
{
    (void)t, (void)d, (void)p, (void)s;
    return FALSE;
}
static BOOLEAN kx_ExCancelTimer(PEX_TIMER t, PVOID p) { (void)t, (void)p; return FALSE; }
static BOOLEAN kx_ExDeleteTimer(PEX_TIMER t, BOOLEAN c, BOOLEAN w, PVOID p)
{
    (void)t, (void)c, (void)w, (void)p;
    return TRUE;
}

/* Work items queue here; kx_pump() runs them at PASSIVE with no lock held,
 * as the system worker thread would. */
#define KX_WORK_MAX 64
static PWORK_QUEUE_ITEM kx_work[KX_WORK_MAX];
static ULONG kx_work_count;
ULONG kx_work_queued;
static VOID kx_ExQueueWorkItem(PWORK_QUEUE_ITEM w, WORK_QUEUE_TYPE t)
{
    (void)t;
    kx_work_queued++;
    if (kx_work_count >= KX_WORK_MAX)
        kx_trap("work queue overflow");
    kx_work[kx_work_count++] = w;
}
void kx_pump(void)
{
    while (kx_work_count != 0) {
        PWORK_QUEUE_ITEM w = kx_work[0];
        for (ULONG i = 1; i < kx_work_count; i++)
            kx_work[i - 1] = kx_work[i];
        kx_work_count--;
        if (kx_pushlocks_held != 0 || kx_critical != 0 || kx_irql != PASSIVE_LEVEL)
            kx_trap("work item pumped with a lock held");
        w->WorkerRoutine(w->Parameter);
    }
}

static ULONG_PTR kx_KeIpiGenericCall(PKIPI_BROADCAST_WORKER f, ULONG_PTR c) { return f(c); }
static VOID kx_KeFlushWriteBuffer(void) {}
VOID KeFlushIoBuffers(PMDL m, BOOLEAN r, BOOLEAN d) { (void)m, (void)r, (void)d; }
static HANDLE kx_PsGetCurrentProcessId(void) { return (HANDLE)(ULONG_PTR)0x1234; }
static ULONG kx_DbgPrintEx(ULONG c, ULONG l, PCSTR f, ...) { (void)c, (void)l, (void)f; return 0; }
static VOID kx_KeBugCheckEx(ULONG code, ULONG_PTR a, ULONG_PTR b, ULONG_PTR c, ULONG_PTR d)
{
    kx_say("\nKeBugCheckEx ");
    kx_hex(code, 8);
    (void)a, (void)b, (void)c, (void)d;
    kx_trap("KeBugCheckEx");
}

/* ---- Rtl -------------------------------------------------------------------- */

static VOID kx_RtlInitUnicodeString(PUNICODE_STRING s, PCWSTR p)
{
    s->Buffer = (PWSTR)p;
    s->Length = 0;
    if (p != NULL)
        while (p[s->Length / 2])
            s->Length += 2;
    s->MaximumLength = s->Length + 2;
}
static SIZE_T kx_RtlCompareMemory(const VOID *a, const VOID *b, SIZE_T n)
{
    const UCHAR *x = a, *y = b;
    SIZE_T i = 0;
    while (i < n && x[i] == y[i])
        i++;
    return i;
}
static VOID kx_RtlInitializeBitMap(PRTL_BITMAP h, PULONG b, ULONG n)
{
    h->Buffer = b;
    h->SizeOfBitMap = n;
}
static int kx_bit(PRTL_BITMAP h, ULONG i) { return (h->Buffer[i / 32] >> (i % 32)) & 1; }
static VOID kx_RtlSetBits(PRTL_BITMAP h, ULONG s, ULONG n)
{
    for (ULONG i = s; i < s + n; i++)
        h->Buffer[i / 32] |= 1u << (i % 32);
}
static VOID kx_RtlClearBits(PRTL_BITMAP h, ULONG s, ULONG n)
{
    for (ULONG i = s; i < s + n; i++)
        h->Buffer[i / 32] &= ~(1u << (i % 32));
}
static VOID kx_RtlClearAllBits(PRTL_BITMAP h) { kx_RtlClearBits(h, 0, h->SizeOfBitMap); }
static ULONG kx_RtlNumberOfSetBitsInRange(PRTL_BITMAP h, ULONG s, ULONG n)
{
    ULONG c = 0;
    for (ULONG i = s; i < s + n && i < h->SizeOfBitMap; i++)
        c += (ULONG)kx_bit(h, i);
    return c;
}
static ULONG kx_RtlNumberOfSetBits(PRTL_BITMAP h)
{
    return kx_RtlNumberOfSetBitsInRange(h, 0, h->SizeOfBitMap);
}
static ULONG kx_RtlFindClearBits(PRTL_BITMAP h, ULONG n, ULONG hint)
{
    (void)hint;
    for (ULONG s = 0; s + n <= h->SizeOfBitMap; s++) {
        ULONG k = 0;
        while (k < n && !kx_bit(h, s + k))
            k++;
        if (k == n)
            return s;
    }
    return 0xffffffffu;
}

/* ---- registry ---------------------------------------------------------------- */

struct kx_value kx_values[KX_VALUES];
ULONG kx_value_count;
ULONG kx_registry_writes;
ULONG kx_registry_writes_locked; /* writes made while APCs were disabled */
ULONG kx_registry_flushes;

static int kx_name_eq(const WCHAR *a, USHORT alen, const WCHAR *b)
{
    USHORT i;
    for (i = 0; i < alen / 2; i++)
        if (a[i] != b[i] || b[i] == 0)
            return 0;
    return b[i] == 0;
}
struct kx_value *kx_find_value(const WCHAR *name)
{
    for (ULONG i = 0; i < kx_value_count; i++) {
        const WCHAR *a = kx_values[i].name;
        const WCHAR *b = name;
        while (*a && *a == *b)
            a++, b++;
        if (*a == 0 && *b == 0)
            return &kx_values[i];
    }
    return NULL;
}
static struct kx_value *kx_find_us(PUNICODE_STRING n)
{
    for (ULONG i = 0; i < kx_value_count; i++)
        if (kx_name_eq(n->Buffer, n->Length, kx_values[i].name))
            return &kx_values[i];
    return NULL;
}
static NTSTATUS kx_IoOpenDeviceRegistryKey(PDEVICE_OBJECT d, ULONG t, ACCESS_MASK a, PHANDLE k)
{
    (void)d, (void)t, (void)a;
    *k = (HANDLE)1;
    return STATUS_SUCCESS;
}
static NTSTATUS kx_ZwOpenKey(PHANDLE k, ACCESS_MASK a, POBJECT_ATTRIBUTES o)
{
    (void)a, (void)o;
    *k = (HANDLE)2;
    return STATUS_SUCCESS;
}
static NTSTATUS kx_ZwCreateKey(PHANDLE k, ACCESS_MASK a, POBJECT_ATTRIBUTES o, ULONG i,
                               PUNICODE_STRING c, ULONG op, PULONG d)
{
    (void)a, (void)o, (void)i, (void)c, (void)op;
    *k = (HANDLE)2;
    if (d != NULL)
        *d = REG_OPENED_EXISTING_KEY;
    return STATUS_SUCCESS;
}
static NTSTATUS kx_ZwDeleteKey(HANDLE k) { (void)k; return STATUS_SUCCESS; }
static NTSTATUS kx_ZwClose(HANDLE k) { (void)k; return STATUS_SUCCESS; }
static struct kx_value *kx_last_written; /* H-U2: the value a ZwFlushKey is counted against */
static NTSTATUS kx_ZwFlushKey(HANDLE k)
{
    (void)k;
    kx_registry_flushes++;
    if (kx_last_written != NULL)
        kx_last_written->flushes++;
    return STATUS_SUCCESS;
}
static NTSTATUS kx_ZwSetValueKey(HANDLE k, PUNICODE_STRING n, ULONG ti, ULONG type, PVOID data,
                                 ULONG size)
{
    struct kx_value *v;
    (void)k, (void)ti;
    kx_registry_writes++;
    if (kx_KeAreApcsDisabled() || kx_pushlocks_held != 0)
        kx_registry_writes_locked++;
    if (size > KX_VALUE_BYTES || n->Length / 2 >= KX_NAME_CHARS)
        kx_trap("ZwSetValueKey value too large for the replay registry");
    v = kx_find_us(n);
    if (v == NULL) {
        if (kx_value_count >= KX_VALUES)
            kx_trap("replay registry full");
        v = &kx_values[kx_value_count++];
        for (USHORT i = 0; i < n->Length / 2; i++)
            v->name[i] = n->Buffer[i];
        v->name[n->Length / 2] = 0;
    }
    v->type = type;
    v->size = size;
    memcpy(v->data, data, size);
    v->writes++;
    kx_last_written = v;
    return STATUS_SUCCESS;
}
static NTSTATUS kx_ZwQueryValueKey(HANDLE k, PUNICODE_STRING n, KEY_VALUE_INFORMATION_CLASS c,
                                   PVOID out, ULONG len, PULONG result)
{
    struct kx_value *v = kx_find_us(n);
    (void)k;
    if (v == NULL || !v->preset)
        return STATUS_OBJECT_NAME_NOT_FOUND;
    if (c == KeyValuePartialInformation) {
        ULONG need = FIELD_OFFSET(KEY_VALUE_PARTIAL_INFORMATION, Data) + v->size;
        *result = need;
        if (len < need)
            return STATUS_BUFFER_TOO_SMALL;
        KEY_VALUE_PARTIAL_INFORMATION *p = out;
        p->TitleIndex = 0;
        p->Type = v->type;
        p->DataLength = v->size;
        memcpy(p->Data, v->data, v->size);
        return STATUS_SUCCESS;
    }
    return STATUS_INVALID_PARAMETER;
}

/* Values the replay presets are readable; everything the driver writes is
 * write-only to it (the driver never reads back its own diagnostics). */
void kx_preset_dword(const WCHAR *name, ULONG value)
{
    struct kx_value *v = &kx_values[kx_value_count++];
    ULONG i = 0;
    for (; name[i]; i++)
        v->name[i] = name[i];
    v->name[i] = 0;
    v->type = REG_DWORD;
    v->size = 4;
    memcpy(v->data, &value, 4);
    v->preset = 1;
}

/* ---- not reachable from the replay: trap ------------------------------------ */

VOID DxgkInitialize(void) { kx_trap("DxgkInitialize"); }
/* Imports the driver gained after this replay was written (process identity for the DWM gate, the J813 arms'
 * consumption, the display owner's service thread, bitmap pools, device properties). None is on a replayed path:
 * each traps, so a case that reaches one fails loudly instead of running on a guess. */
#define KX_TRAP_IMPORT(name) static void kx_##name(void) { kx_trap(#name); }
KX_TRAP_IMPORT(ZwDeleteValueKey)
KX_TRAP_IMPORT(SeCaptureSubjectContext)
KX_TRAP_IMPORT(SeLockSubjectContext)
KX_TRAP_IMPORT(SeUnlockSubjectContext)
KX_TRAP_IMPORT(SeReleaseSubjectContext)
KX_TRAP_IMPORT(SeTokenIsAdmin)
KX_TRAP_IMPORT(RtlFindClearBitsAndSet)
KX_TRAP_IMPORT(RtlAreBitsSet)
KX_TRAP_IMPORT(RtlEqualUnicodeString)
KX_TRAP_IMPORT(PsCreateSystemThread)
KX_TRAP_IMPORT(PsTerminateSystemThread)
KX_TRAP_IMPORT(ObReferenceObjectByHandle)
KX_TRAP_IMPORT(ObfDereferenceObject)
KX_TRAP_IMPORT(KeInitializeMutex)
KX_TRAP_IMPORT(KeReleaseMutex)
KX_TRAP_IMPORT(IoGetDeviceProperty)

/* ---- the import table ----------------------------------------------------------- */

#define KX_IMP(name) void *__imp_##name = (void *)kx_##name;
KX_IMP(ExAllocatePool2)
KX_IMP(ExFreePoolWithTag)
KX_IMP(MmAllocateContiguousMemorySpecifyCache)
KX_IMP(MmAllocateContiguousMemorySpecifyCacheNode)
KX_IMP(MmFreeContiguousMemory)
KX_IMP(MmFreeContiguousMemorySpecifyCache)
KX_IMP(MmGetPhysicalAddress)
KX_IMP(MmMapIoSpaceEx)
KX_IMP(MmUnmapIoSpace)
KX_IMP(MmAllocateMappingAddress)
KX_IMP(MmFreeMappingAddress)
KX_IMP(MmMapLockedPagesSpecifyCache)
KX_IMP(MmMapLockedPagesWithReservedMapping)
KX_IMP(MmUnmapLockedPages)
KX_IMP(MmUnmapReservedMapping)
KX_IMP(MmCopyMemory)
KX_IMP(MmGetPhysicalMemoryRanges)
KX_IMP(KeQueryPerformanceCounter)
KX_IMP(KeDelayExecutionThread)
KX_IMP(KeStallExecutionProcessor)
KX_IMP(KeGetCurrentIrql)
KX_IMP(KeAreApcsDisabled)
KX_IMP(KeEnterCriticalRegion)
KX_IMP(KeLeaveCriticalRegion)
KX_IMP(ExAcquirePushLockExclusiveEx)
KX_IMP(ExReleasePushLockExclusiveEx)
KX_IMP(ExAcquirePushLockSharedEx)
KX_IMP(ExReleasePushLockSharedEx)
KX_IMP(KeInitializeSpinLock)
KX_IMP(KeAcquireSpinLockRaiseToDpc)
KX_IMP(KeReleaseSpinLock)
KX_IMP(ExAcquireFastMutex)
KX_IMP(ExReleaseFastMutex)
KX_IMP(ExTryToAcquireFastMutex)
KX_IMP(ExInitializeRundownProtection)
KX_IMP(ExReInitializeRundownProtection)
KX_IMP(ExAcquireRundownProtection)
KX_IMP(ExReleaseRundownProtection)
KX_IMP(ExWaitForRundownProtectionRelease)
KX_IMP(KeInitializeEvent)
KX_IMP(KeSetEvent)
KX_IMP(KeReadStateEvent)
KX_IMP(KeWaitForSingleObject)
KX_IMP(KeInitializeDpc)
KX_IMP(KeInsertQueueDpc)
KX_IMP(KeRemoveQueueDpc)
KX_IMP(KeFlushQueuedDpcs)
KX_IMP(KeInitializeTimerEx)
KX_IMP(KeSetTimer)
KX_IMP(KeCancelTimer)
KX_IMP(ExAllocateTimer)
KX_IMP(ExSetTimer)
KX_IMP(ExCancelTimer)
KX_IMP(ExDeleteTimer)
KX_IMP(ExQueueWorkItem)
KX_IMP(KeIpiGenericCall)
KX_IMP(KeFlushWriteBuffer)
KX_IMP(PsGetCurrentProcessId)
KX_IMP(DbgPrintEx)
KX_IMP(KeBugCheckEx)
KX_IMP(RtlInitUnicodeString)
KX_IMP(RtlCompareMemory)
KX_IMP(RtlInitializeBitMap)
KX_IMP(RtlSetBits)
KX_IMP(RtlClearBits)
KX_IMP(RtlClearAllBits)
KX_IMP(RtlNumberOfSetBits)
KX_IMP(RtlNumberOfSetBitsInRange)
KX_IMP(RtlFindClearBits)
KX_IMP(IoOpenDeviceRegistryKey)
KX_IMP(ZwOpenKey)
KX_IMP(ZwCreateKey)
KX_IMP(ZwDeleteKey)
KX_IMP(ZwClose)
KX_IMP(ZwFlushKey)
KX_IMP(ZwSetValueKey)
KX_IMP(ZwQueryValueKey)
/* Traps for the imports the driver gained after this replay was written (see KX_TRAP_IMPORT above). */
KX_IMP(ZwDeleteValueKey)
KX_IMP(SeCaptureSubjectContext)
KX_IMP(SeLockSubjectContext)
KX_IMP(SeUnlockSubjectContext)
KX_IMP(SeReleaseSubjectContext)
KX_IMP(SeTokenIsAdmin)
KX_IMP(RtlFindClearBitsAndSet)
KX_IMP(RtlAreBitsSet)
KX_IMP(RtlEqualUnicodeString)
KX_IMP(PsCreateSystemThread)
KX_IMP(PsTerminateSystemThread)
KX_IMP(ObReferenceObjectByHandle)
KX_IMP(ObfDereferenceObject)
KX_IMP(KeInitializeMutex)
KX_IMP(KeReleaseMutex)
KX_IMP(IoGetDeviceProperty)
