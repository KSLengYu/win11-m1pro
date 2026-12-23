/* SPDX-License-Identifier: MIT */
#include <windows.h>
#include <stdio.h>
#include <assert.h>
#include "tritonDdiGuard.h"

#define TRITON_DDI_MAX_DEVICES 64u
struct TritonDdiControl {
    const void *owner;
    CRITICAL_SECTION mutex;
    volatile LONG active;
    bool in_use;
    bool closing;
    bool starting;
    ULONGLONG last_processing;
    void (*process_runtime)(const void *);
};
static SRWLOCK registry_lock = SRWLOCK_INIT;
static struct TritonDdiControl controls[TRITON_DDI_MAX_DEVICES];
static _Thread_local unsigned local_depth[TRITON_DDI_MAX_DEVICES];

static unsigned control_index(const struct TritonDdiControl *control)
{
    return (unsigned)(control - controls);
}

static void preserve_invalid_destruction(const char *reason)
{
    fprintf(stderr, "triton: invalid reentrant device destruction (%s); "
                    "preserving active objects, process cleanup required\n", reason);
    fflush(stderr);
    for (;;) Sleep(1000);
}

bool tritonDdiEnter(const void *owner, TritonDdiScope *scope)
{
    if (!owner || !scope) return false;
    struct TritonDdiControl *control = NULL;
    AcquireSRWLockExclusive(&registry_lock);
    for (unsigned i = 0; i < TRITON_DDI_MAX_DEVICES; ++i) {
        if (controls[i].in_use && controls[i].owner == owner) {
            if (!controls[i].closing &&
                (!controls[i].starting || local_depth[i] != 0)) {
                control = &controls[i];
                InterlockedIncrement(&control->active);
            }
            break;
        }
    }
    ReleaseSRWLockExclusive(&registry_lock);
    if (!control) return false;
    EnterCriticalSection(&control->mutex);
    ++local_depth[control_index(control)];
    scope->control = control;
    return true;
}

bool tritonDdiCreate(const void *owner, TritonDdiScope *scope,
                     void (*abort_create)(const void *),
                     void (*process_runtime)(const void *))
{
    if (!owner || !scope) return false;
    struct TritonDdiControl *control = NULL;
    AcquireSRWLockExclusive(&registry_lock);
    for (unsigned i = 0; i < TRITON_DDI_MAX_DEVICES; ++i) {
        if (controls[i].in_use && controls[i].owner == owner) {
            ReleaseSRWLockExclusive(&registry_lock);
            return false;
        }
    }
    for (unsigned i = 0; i < TRITON_DDI_MAX_DEVICES; ++i) {
        if (!controls[i].in_use) {
            control = &controls[i];
            if (!InitializeCriticalSectionEx(&control->mutex, 0, 0)) {
                control = NULL;
                break;
            }
            control->owner = owner;
            control->closing = false;
            control->starting = true;
            control->last_processing = 0;
            control->process_runtime = process_runtime;
            control->active = 1;
            control->in_use = true;
            break;
        }
    }
    ReleaseSRWLockExclusive(&registry_lock);
    if (!control) return false;
    EnterCriticalSection(&control->mutex);
    ++local_depth[control_index(control)];
    scope->control = control;
    scope->construction = true;
    scope->abort_create = abort_create;
    return true;
}

void *tritonDdiCloseBegin(const void *owner)
{
    struct TritonDdiControl *control = NULL;
    bool duplicate = false;
    AcquireSRWLockExclusive(&registry_lock);
    for (unsigned i = 0; i < TRITON_DDI_MAX_DEVICES; ++i) {
        if (controls[i].in_use && controls[i].owner == owner) {
            control = &controls[i];
            duplicate = control->closing;
            control->closing = true;
            break;
        }
    }
    ReleaseSRWLockExclusive(&registry_lock);
    if (!control) return NULL;
    if (duplicate || local_depth[control_index(control)] != 0)
        preserve_invalid_destruction(duplicate ? "duplicate close" : "active caller");
    /* No serializer or registry lock held: admitted waiters must finish. */
    while (InterlockedCompareExchange(&control->active, 0, 0) != 0)
        Sleep(1);
    return control;
}

void tritonDdiCloseEnd(void *opaque)
{
    struct TritonDdiControl *control = opaque;
    if (!control) return;
    assert(control->closing && control->active == 0);
    DeleteCriticalSection(&control->mutex);
    AcquireSRWLockExclusive(&registry_lock);
    control->owner = NULL;
    control->in_use = false;
    ReleaseSRWLockExclusive(&registry_lock);
}

void tritonDdiDispose(void **control)
{
    tritonDdiCloseEnd(*control);
}

void tritonDdiLeave(TritonDdiScope *scope)
{
    struct TritonDdiControl *control = scope->control;
    if (!control) return;
    const void *owner = control->owner;
    bool rollback = scope->construction && !scope->committed;
    scope->control = NULL;
    if (rollback && scope->abort_create)
        scope->abort_create(owner);
    unsigned index = control_index(control);
    void (*process_runtime)(const void *) = NULL;
    if (scope->progress && local_depth[index] == 1 && control->process_runtime) {
        ULONGLONG now = GetTickCount64();
        if (now != control->last_processing) {
            control->last_processing = now;
            process_runtime = control->process_runtime;
        }
    }
    if (scope->construction && scope->committed) {
        AcquireSRWLockExclusive(&registry_lock);
        control->starting = false;
        ReleaseSRWLockExclusive(&registry_lock);
    }
    assert(local_depth[index] != 0);
    LeaveCriticalSection(&control->mutex);
    /* The body no longer uses mutable device state. Keep admission/TLS
     * participation through runtime housekeeping, but release the mutex so
     * callback-triggered child cleanup can enter on either thread. */
    if (process_runtime) process_runtime(owner);
    --local_depth[index];
    InterlockedDecrement(&control->active);
    /* After decrement, ordinary leave never touches the control again. */
    if (rollback)
        tritonDdiCloseEnd(tritonDdiCloseBegin(owner));
}
