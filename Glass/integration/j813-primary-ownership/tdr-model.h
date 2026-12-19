/* SPDX-License-Identifier: MIT */
/* Ruling 10 (M4): what the actual AgxwG17RenderTimeout, AgxwG17rTakeTimeoutLocked
 * and AgxwG17rServiceLocked (extracted into actual.h by run-standard-scanout.py)
 * call, modelled. agxw_g17_boot_fault counts as reaching cpu_stop_all: the real
 * one calls it unconditionally (source-checked by the runner). Included only by
 * the standard-scanout workflow, after standard-shim.h's G17R state model. */
#ifndef J813_TDR_MODEL_H
#define J813_TDR_MODEL_H
typedef unsigned short USHORT;
typedef unsigned long long ULONGLONG;
#define AGXW_G17_DDI_RESET 15
#define AGXW_G17_DDI_RESTART 16
#define AGXW_G17_DDI_SERVICE 17
#define AGXW_G17_REASON_TIMEOUT 25
#define AGXW_G17_REASON_JOB_FAULTED 26
#define AGXW_G17_JOB_ERR_TIMEOUT (-9)
static int model_unified_owner = 1;
static unsigned tdr_records, tdr_poll_arms, tdr_cpu_stop_all, tdr_drops, tdr_boot_polls, tdr_slot_services, tdr_stalls;
static BOOLEAN AgxwIsUnifiedOwner(PAGXW_ADAPTER a) { (void)a; return model_unified_owner; }
static void AgxwG17rRecord(AGXW_G17R_STATE *s, USHORT d, USHORT r, LONG st, ULONG w, ULONGLONG x)
{ (void)s; (void)d; (void)r; (void)st; (void)w; (void)x; tdr_records++; }
static BOOLEAN AgxwCompletionArmPoll(PAGXW_ADAPTER a) { (void)a; tdr_poll_arms++; return TRUE; }
static void agxw_g17_boot_fault(struct model_boot *b, int status, uint64_t detail)
{ (void)status; (void)detail; b->faulted = 1; tdr_cpu_stop_all++; }
static int agxw_g17_boot_poll(struct model_boot *b) { (void)b; tdr_boot_polls++; return 0; }
static void AgxwG17rDropOutstanding(AGXW_G17R_STATE *s)
{ for (unsigned v = 0; v < AGXW_G17R_SLOTS; v++) s->Vm[v].Inflight = 0; tdr_drops++; }
static void AgxwG17rLose(AGXW_G17R_STATE *s, struct agxw_g17_job *j, LONG r) { (void)j; (void)r; s->Lost = 1; }
static int AgxwG17rServiceSlotLocked(AGXW_G17R_STATE *s, ULONG v) { (void)s; (void)v; tdr_slot_services++; return 0; }
static void AgxwG17rStallLocked(AGXW_G17R_STATE *s) { (void)s; tdr_stalls++; }
#endif
