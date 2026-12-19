/* SPDX-License-Identifier: MIT */
/*
 * j813-display-record-flush: the J813 owner's record writes
 * (drivers/AppleDisplay/AppleDisplayDirectSessionPlatform.c), harness entry H-U3 of the 0.20.3.0 design (A0).
 *
 * run.py extracts, from the source and never rewritten:
 * - J813sWriteRecord and J813sWriteRecords;
 * - the service thread's record block (J813sServiceThread, from the Dirty exchange to the J813sWriteRecords call);
 * - the record-write call of each other caller (J813sCaptureCrashlog, AppleDisplayDirectSessionGateRun,
 *   AppleDisplayDirectOwnerStart, AppleDisplayDirectOwnerCollect, AppleDisplayDirectOwnerBurst,
 *   AppleDisplayDirectOwnerStop), each as its own function's call expression.
 * It writes them into record-flush.inc, which this file includes after the kernel model below.
 *
 * The registry model counts ZwSetValueKey per value name and ZwFlushKey against the value last written (every
 * flush in SP follows the write it makes durable, SP:545-547). Each check prints "FAIL <case>: <check>" when false;
 * each case prints "CASE PASS|FAIL <case> | <row>".
 */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

typedef int32_t NTSTATUS;
typedef uint32_t ULONG;
typedef int32_t LONG;
typedef uint8_t UCHAR, *PUCHAR;
typedef unsigned char BOOLEAN;
typedef size_t SIZE_T;
typedef void VOID, *PVOID, *HANDLE;
typedef HANDLE *PHANDLE;
typedef wchar_t WCHAR;
typedef const WCHAR *PCWSTR;
typedef uint32_t ACCESS_MASK;
typedef struct { int unused; } DEVICE_OBJECT, *PDEVICE_OBJECT;
typedef struct {
    uint16_t Length, MaximumLength;
    const WCHAR *Buffer;
} UNICODE_STRING;

#define TRUE 1
#define FALSE 0
#define NT_SUCCESS(s) ((NTSTATUS)(s) >= 0)
#define STATUS_SUCCESS ((NTSTATUS)0x00000000)
#define STATUS_BUFFER_TOO_SMALL ((NTSTATUS)0xC0000023)
#define STATUS_UNSUCCESSFUL ((NTSTATUS)0xC0000001)
#define REG_BINARY 3u
#define PLUGPLAY_REGKEY_DEVICE 1u
#define KEY_SET_VALUE 0x0002u
#define MAXULONG 0xffffffffu

static LONG InterlockedExchange(volatile LONG *Target, LONG Value)
{
    LONG Old = *Target;
    *Target = Value;
    return Old;
}

/* ---- the registry model ---------------------------------------------------------------------------------- */

#define REG_VALUES 16
static struct reg_value {
    WCHAR name[64];
    ULONG writes, flushes, size;
} reg[REG_VALUES];
static int reg_count;
static struct reg_value *reg_last;
static ULONG reg_opens, reg_closes;

static NTSTATUS IoOpenDeviceRegistryKey(PDEVICE_OBJECT Pdo, ULONG Type, ACCESS_MASK Access, PHANDLE Key)
{
    (void)Type, (void)Access;
    if (Pdo == NULL)
        return STATUS_UNSUCCESSFUL;
    reg_opens++;
    *Key = (HANDLE)Pdo;
    return STATUS_SUCCESS;
}
static VOID RtlInitUnicodeString(UNICODE_STRING *Name, PCWSTR Source)
{
    Name->Buffer = Source;
    Name->Length = (uint16_t)(wcslen(Source) * sizeof(WCHAR));
    Name->MaximumLength = (uint16_t)(Name->Length + sizeof(WCHAR));
}
static NTSTATUS ZwSetValueKey(HANDLE Key, UNICODE_STRING *Name, ULONG TitleIndex, ULONG Type, PVOID Data,
                              ULONG Size)
{
    struct reg_value *v = NULL;
    (void)Key, (void)TitleIndex, (void)Data;
    if (Type != REG_BINARY)
        return STATUS_UNSUCCESSFUL;
    for (int i = 0; i < reg_count; i++)
        if (wcscmp(reg[i].name, Name->Buffer) == 0)
            v = &reg[i];
    if (v == NULL) {
        if (reg_count == REG_VALUES || wcslen(Name->Buffer) >= 64)
            return STATUS_UNSUCCESSFUL;
        v = &reg[reg_count++];
        wcscpy(v->name, Name->Buffer);
    }
    v->writes++;
    v->size = Size;
    reg_last = v;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwFlushKey(HANDLE Key)
{
    (void)Key;
    if (reg_last != NULL)
        reg_last->flushes++;
    return STATUS_SUCCESS;
}
static NTSTATUS ZwClose(HANDLE Key)
{
    (void)Key;
    reg_closes++;
    return STATUS_SUCCESS;
}
static struct reg_value *reg_find(PCWSTR name)
{
    for (int i = 0; i < reg_count; i++)
        if (wcscmp(reg[i].name, name) == 0)
            return &reg[i];
    return NULL;
}
static ULONG reg_writes(PCWSTR name) { struct reg_value *v = reg_find(name); return v ? v->writes : 0u; }
static ULONG reg_flushes(PCWSTR name) { struct reg_value *v = reg_find(name); return v ? v->flushes : 0u; }
static void reg_reset(void)
{
    memset(reg, 0, sizeof(reg));
    reg_count = 0;
    reg_last = NULL;
    reg_opens = reg_closes = 0;
}

/* ---- the run, and the service thread's other calls -------------------------------------------------------- */

#define ASI_DIRECT_OWNER_RECORD_SIZE 0x1800u
typedef struct _DIRECT_SESSION_RUN {
    UCHAR *Record;
    PDEVICE_OBJECT Pdo;
    ULONG Arm;
    UCHAR OwnerRecord[ASI_DIRECT_OWNER_RECORD_SIZE];
    volatile LONG Dirty;
    UCHAR BurstRecord[ASI_DIRECT_OWNER_RECORD_SIZE];
} J813S_RUN, *PDIRECT_SESSION_RUN;

static SIZE_T model_serialize_size = 0x400u;
static ULONG model_serialize_calls, model_unlock_calls, model_deliver_calls;
static uint64_t model_now_us;
static SIZE_T J813sSerialize(PDIRECT_SESSION_RUN Run) { (void)Run; model_serialize_calls++; return model_serialize_size; }
static uint64_t J813sNowUs(void *Opaque) { (void)Opaque; return model_now_us; }
static VOID J813sUnlock(PDIRECT_SESSION_RUN Run) { (void)Run; model_unlock_calls++; }
static VOID J813sDeliver(PDIRECT_SESSION_RUN Run) { (void)Run; model_deliver_calls++; }

#include "record-flush.inc"

/* ---- cases --------------------------------------------------------------------------------------------- */

static unsigned checks, failures, case_failures;
static const char *current_case = "setup";
static void check(int ok, const char *what)
{
    checks++;
    if (!ok) {
        failures++;
        case_failures++;
        printf("FAIL %s: %s\n", current_case, what);
    }
}
static void begin_case(const char *name)
{
    current_case = name;
    case_failures = 0;
    reg_reset();
}
static void end_case(const char *row)
{
    printf("CASE %s %s | %s\n", case_failures == 0 ? "PASS" : "FAIL", current_case, row);
}

static UCHAR session_record[0x400];
static DEVICE_OBJECT pdo;
static J813S_RUN run;

static void run_init(void)
{
    memset(&run, 0, sizeof(run));
    run.Record = session_record;
    run.Pdo = &pdo;
    run.Arm = ASI_DIRECT_GATE_ARM_G; /* gate 6: an owner arm, so both records are written */
}

#define SESSION L"AppleDisplayDirectSessionV1"
#define OWNER L"AppleDisplayDirectOwnerV1"
#define CRASHLOG L"AppleDisplayDirectCrashlogV1"

/* The harness entry itself: the extracted block decides like the thread (a dirty pass writes, a quiet pass inside
 * the period does not), and the extracted writers write both records once with balanced key handles. */
static void record_harness_reach(void)
{
    uint64_t last = 0;
    BOOLEAN wrote;

    begin_case("record_harness_reach");
    run_init();
    check(J813S_OWNER_ARM(run.Arm), "gate 6 is an owner arm (J813S_OWNER_ARM)");
    model_now_us = 1000000u;
    run.Dirty = 0;
    wrote = record_service_pass(&run, model_now_us, &last);
    check(!wrote && reg_writes(SESSION) == 0u && reg_writes(OWNER) == 0u,
          "a quiet pass inside the period writes nothing");
    run.Dirty = 1;
    wrote = record_service_pass(&run, model_now_us, &last);
    check(wrote && run.Dirty == 0, "a dirty pass writes and takes the dirty flag");
    check(reg_writes(SESSION) == 1u && reg_writes(OWNER) == 1u,
          "a dirty pass writes the session record once and the owner record once");
    check(reg_opens == 2u && reg_closes == 2u, "every key opened by a record write is closed");
    check(last == model_now_us, "a written pass moves the period's start to its time");
    check(model_serialize_calls == 1u && model_unlock_calls == 2u && model_deliver_calls == 2u,
          "the block serializes only when it writes, and unlocks and delivers on every pass");
    reg_reset();
    check(NT_SUCCESS(record_call_crashlog(&pdo, session_record, 0x200u)) && reg_writes(CRASHLOG) == 1u &&
              reg_count == 1, "the crashlog call writes AppleDisplayDirectCrashlogV1 once");
    reg_reset();
    check(NT_SUCCESS(record_call_gate(&run)) && reg_writes(SESSION) == 1u && reg_writes(OWNER) == 1u,
          "the gate call writes the session and owner records once each");
    reg_reset();
    check(NT_SUCCESS(record_call_start(&run)) && reg_writes(SESSION) == 1u && reg_writes(OWNER) == 1u,
          "the owner start call writes the session and owner records once each");
    reg_reset();
    check(NT_SUCCESS(record_call_stop(&run, 0x400u)) && reg_writes(SESSION) == 1u && reg_writes(OWNER) == 1u,
          "the stop call writes the session and owner records once each");
    reg_reset();
    check(NT_SUCCESS(record_call_collect(&run)) && reg_writes(OWNER) == 1u && reg_count == 1,
          "the collect call writes the owner record once");
    reg_reset();
    check(NT_SUCCESS(record_call_burst(&run)) && reg_writes(OWNER) == 1u && reg_count == 1,
          "the burst call writes the owner record once");
    end_case("the extracted record block and writers run; per-value counters");
}

/* ---- U3 (design A4): no key flush on the periodic ten-second write -------------------------------------- */

/* Case 25: a period-only write (nothing dirty, ten seconds since the last record) writes both records, unflushed. */
static void c3_periodic(void)
{
    uint64_t last = 0;
    BOOLEAN wrote;

    begin_case("c3_periodic");
    run_init();
    run.Dirty = 0;
    model_now_us = J813S_RECORD_PERIOD_US;
    wrote = record_service_pass(&run, model_now_us, &last);
    check(wrote, "ten seconds since the last record: the pass writes");
    check(reg_writes(SESSION) == 1u && reg_writes(OWNER) == 1u,
          "a period-only write: ZwSetValueKey x2 (session, owner)");
    check(reg_flushes(SESSION) == 0u && reg_flushes(OWNER) == 0u, "a period-only write: ZwFlushKey x0");
    end_case("the service thread's ten-second write, nothing dirty");
}

/* Case 26: a dirty write keeps its flushes (also when the period has elapsed too). */
static void c3_dirty(void)
{
    uint64_t last = 0;

    begin_case("c3_dirty");
    run_init();
    run.Dirty = 1;
    model_now_us = 1000u;
    (void)record_service_pass(&run, model_now_us, &last);
    check(reg_writes(SESSION) == 1u && reg_writes(OWNER) == 1u, "a dirty write: ZwSetValueKey x2");
    check(reg_flushes(SESSION) == 1u && reg_flushes(OWNER) == 1u, "a dirty write: ZwFlushKey x2");
    reg_reset();
    run.Dirty = 1;
    model_now_us = 3u * J813S_RECORD_PERIOD_US;
    (void)record_service_pass(&run, model_now_us, &last);
    check(reg_flushes(SESSION) == 1u && reg_flushes(OWNER) == 1u,
          "dirty with the period also elapsed: ZwFlushKey x2");
    end_case("the service thread's write of a dirty run");
}

/* Case 27: the stop write (SP's AppleDisplayDirectOwnerStop) keeps its flushes. */
static void c3_stop(void)
{
    begin_case("c3_stop");
    run_init();
    check(NT_SUCCESS(record_call_stop(&run, 0x400u)), "the stop write succeeds");
    check(reg_flushes(SESSION) == 1u && reg_flushes(OWNER) == 1u, "the stop write: ZwFlushKey x2");
    end_case("AppleDisplayDirectOwnerStop's record write");
}

/* Case 28: every other caller keeps its flushes. */
static void c3_other_callers(void)
{
    begin_case("c3_other_callers");
    run_init();
    (void)record_call_gate(&run);
    check(reg_flushes(SESSION) == 1u && reg_flushes(OWNER) == 1u, "the gate write: ZwFlushKey x2");
    reg_reset();
    (void)record_call_start(&run);
    check(reg_flushes(SESSION) == 1u && reg_flushes(OWNER) == 1u, "the owner start write: ZwFlushKey x2");
    reg_reset();
    (void)record_call_crashlog(&pdo, session_record, 0x200u);
    check(reg_flushes(CRASHLOG) == 1u, "the crashlog write: ZwFlushKey x1");
    reg_reset();
    (void)record_call_collect(&run);
    check(reg_flushes(OWNER) == 1u, "the collect escape's write: ZwFlushKey x1");
    reg_reset();
    (void)record_call_burst(&run);
    check(reg_flushes(OWNER) == 1u, "the burst write: ZwFlushKey x1");
    end_case("gate, owner start, crashlog, collect escape and burst");
}

static void run_cases(void)
{
    record_harness_reach();
    c3_periodic();
    c3_dirty();
    c3_stop();
    c3_other_callers();
}

int main(void)
{
    run_cases();
    printf("checks=%u failures=%u\n", checks, failures);
    printf("RESULT %s\n", failures == 0 ? "PASS" : "FAIL");
    return failures == 0 ? 0 : 1;
}
