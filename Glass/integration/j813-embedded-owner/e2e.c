/* SPDX-License-Identifier: MIT */
#include <assert.h>
#include <stdint.h>
#include <stdbool.h>
#include <stdio.h>
#include <string.h>
#include <stdlib.h>
#include <stdatomic.h>
#include "AppleDisplayDirectCore.h"
#define _Inout_
#define _In_
#define VOID void
#define TRUE true
#define FALSE false
#define PASSIVE_LEVEL 0
#define APPLE_DISPLAY_DIRECT_SESSION 1
#define STATUS_SUCCESS 0
#define STATUS_INVALID_DEVICE_STATE -1
#define STATUS_DEVICE_CONFIGURATION_ERROR -2
#define STATUS_DEVICE_BUSY -3
#define NT_SUCCESS(x) ((x)>=0)
#define RtlCopyMemory memcpy
#define RtlZeroMemory(p,n) memset(p,0,n)
#define KeMemoryBarrier() atomic_thread_fence(memory_order_seq_cst)
#define InterlockedCompareExchange(p,v,c) __sync_val_compare_and_swap(p,c,v)
#define InterlockedExchange(p,v) __sync_lock_test_and_set(p,v)
#define DPFLTR_IHVVIDEO_ID 0
#define DPFLTR_ERROR_LEVEL 0
#define APPLE_DISPLAY_POOL_TAG 0
typedef bool BOOLEAN;
typedef int LONG, NTSTATUS;
typedef size_t SIZE_T;
typedef struct {
    bool Started, EmbeddedResourceInventoryReady, ScanoutQuiescing;
    bool BrightnessInterfaceEnabled;
    int DcpRuntimeLock, ScanoutList, DcpPlatform;
    int preserved_marker;
} APPLE_DISPLAY_DEVICE, *PAPPLE_DISPLAY_DEVICE;
static int failure, stops, frees, irql, active;
static int KeGetCurrentIrql(void) { return irql; }
static int AppleDisplayDirectOwnerActive(void) { return active; }
static void AppleDisplayDirectOwnerStop(void) { ++stops; }
static NTSTATUS AppleDisplayDirectOwnerTryStop(void) { AppleDisplayDirectOwnerStop(); return 0; }
static void ExAcquireFastMutex(int *p) { (void)p; }
static void ExReleaseFastMutex(int *p) { (void)p; }
static void AppleDisplayCursorCloseAdmissionLocked(PAPPLE_DISPLAY_DEVICE d) {(void)d;}
static int AppleDisplayInterfaceCloseAdmission(PAPPLE_DISPLAY_DEVICE d) {(void)d;return 0;}
static void AppleDisplayClosePresentCallback(PAPPLE_DISPLAY_DEVICE d) {(void)d;}
static LONG AppleDisplayInterfaceReferenceCount(PAPPLE_DISPLAY_DEVICE d) {(void)d;return failure==1;}
static int IsListEmpty(int *p) {(void)p;return failure!=2;}
static void DbgPrintEx(int a,int b,const char *s,...) {(void)a;(void)b;(void)s;}
static NTSTATUS AppleDisplayPrepareFinalHandoffLocked(PAPPLE_DISPLAY_DEVICE d,BOOLEAN a,BOOLEAN b) {(void)d;(void)a;(void)b;return failure==3?-3:0;}
static NTSTATUS AppleDisplayStopAsyncConsumers(PAPPLE_DISPLAY_DEVICE d) {(void)d;return failure==4?-3:0;}
static NTSTATUS AppleDisplayDcpPlatformRelease(int *p) {(void)p;return failure==5?-3:0;}
static void AppleDisplayQuiesceChildConnect(PAPPLE_DISPLAY_DEVICE d) {(void)d;}
static void AppleDisplayUnmapFrameBuffer(PAPPLE_DISPLAY_DEVICE d) {(void)d;}
static int AppleDisplayReleaseAsyncOwner(PAPPLE_DISPLAY_DEVICE d) {(void)d;return failure!=6;}
static void ExFreePoolWithTag(void *p,int tag) {(void)p;(void)tag;++frees;}
#include "actual.inc"
static unsigned checks;
#define CHECK(x) do { ++checks; if (!(x)) { fprintf(stderr,"FAIL:%d:%s\n",__LINE__,#x); return 1; } } while(0)
int main(void) {
    APPLE_DISPLAY_DEVICE a={0},b={0};
    struct asi_direct_range ranges[ASI_DIRECT_RESOURCE_COUNT];
    memcpy(ranges,j813_windows,sizeof(ranges));
    CHECK(AppleDisplayLibrarySetDirectResourceInventory(&a,ranges,ASI_DIRECT_RESOURCE_COUNT)==0);
    CHECK(AppleDisplayLibrarySetDirectResourceInventory(&b,ranges,ASI_DIRECT_RESOURCE_COUNT)<0);
    CHECK(AppleDisplayRemoveDeviceCommon(&a,FALSE)==0);
    CHECK(stops==1 && frees==0);
    CHECK(AppleDisplayDirectEmbeddedDevice==NULL && AppleDisplayDirectEmbeddedClaimed==0);
    CHECK(AppleDisplayLibrarySetDirectResourceInventory(&b,ranges,ASI_DIRECT_RESOURCE_COUNT)==0);
    CHECK(AppleDisplayRemoveDeviceCommon(&b,FALSE)==0);
#if HAS_LIFECYCLE
    for (int f=1;f<=6;f++) {
        a=(APPLE_DISPLAY_DEVICE){.preserved_marker=123}; b=(APPLE_DISPLAY_DEVICE){0};
        CHECK(AppleDisplayLibrarySetDirectResourceInventory(&a,ranges,ASI_DIRECT_RESOURCE_COUNT)==0);
        failure=f;
        CHECK(AppleDisplayRemoveDeviceCommon(&a,FALSE)<0);
        CHECK(a.preserved_marker==123 && AppleDisplayDirectEmbeddedDevice==&a);
        CHECK(AppleDisplayDirectEmbeddedEnter(&a)<0);
        CHECK(AppleDisplayLibrarySetDirectResourceInventory(&b,ranges,ASI_DIRECT_RESOURCE_COUNT)<0);
        failure=0;
        CHECK(AppleDisplayRemoveDeviceCommon(&a,FALSE)==0);
        CHECK(AppleDisplayDirectEmbeddedDevice==NULL && AppleDisplayDirectEmbeddedClaimed==0);
    }
    a=(APPLE_DISPLAY_DEVICE){.preserved_marker=456}; b=(APPLE_DISPLAY_DEVICE){0};
    CHECK(AppleDisplayLibrarySetDirectResourceInventory(&a,ranges,ASI_DIRECT_RESOURCE_COUNT)==0);
    CHECK(AppleDisplayRemoveDeviceCommon(&b,FALSE)==0);
    CHECK(AppleDisplayDirectEmbeddedDevice==&a);
    CHECK(AppleDisplayDirectEmbeddedEnter(&a)==0);
    CHECK(AppleDisplayDirectEmbeddedEnter(&a)<0);
    int oldstops=stops;
    CHECK(AppleDisplayRemoveDeviceCommon(&a,TRUE)==STATUS_DEVICE_BUSY);
    CHECK(stops==oldstops && frees==0 && a.preserved_marker==456);
    active=0; /* inactive/stopped owner must not turn into retirement proof */
    CHECK(AppleDisplayRemoveDeviceCommon(&a,FALSE)==STATUS_DEVICE_BUSY);
    CHECK(AppleDisplayDirectEmbeddedDevice==&a && a.EmbeddedResourceInventoryReady);
    CHECK(AppleDisplayLibrarySetDirectResourceInventory(&b,ranges,ASI_DIRECT_RESOURCE_COUNT)<0);
#endif
    printf("{\"result\":\"PASS\",\"checks\":%u}\n",checks);
    return 0;
}
