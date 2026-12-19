/* SPDX-License-Identifier: MIT */
/* Actual platform dispatch/register bodies + real threads. Windows mutex and
 * IRQL effects are modeled; callback exclusion/order is exercised, not copied. */
#include <pthread.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <sched.h>
#include <time.h>
#include "AppleDisplayDirectScanoutCore.h"
#define CHECK(x) do { if (!(x)) { fprintf(stderr,"FAIL %d: %s\n",__LINE__,#x); abort(); } checks++; } while(0)
static unsigned checks;
typedef void VOID;
typedef void *PVOID;
typedef int32_t NTSTATUS;
typedef struct { pthread_mutex_t mutex; atomic_int waiters; } KMUTEX;
typedef struct _DIRECT_SESSION_RUN {
    KMUTEX Lock, CallbackLock;
    struct asi_direct_external External;
    APPLE_DISPLAY_PRESENT_COMPLETION_CALLBACK ExternalCallback;
    PVOID ExternalCallbackContext;
    atomic_int ExternalOwned;
    int Stopped, Quiescing;
} J813S_RUN, *PDIRECT_SESSION_RUN;
static PDIRECT_SESSION_RUN J813sOwner;
#define Executive 0
#define KernelMode 0
#define FALSE 0
#define PASSIVE_LEVEL 0
#define STATUS_SUCCESS 0
#define STATUS_INVALID_PARAMETER (-1)
#define STATUS_DEVICE_BUSY (-2)
static int KeGetCurrentIrql(void) { return 0; }
static int KeWaitForSingleObject(KMUTEX *m,int a,int b,int c,void *d)
{
    (void)a;(void)b;(void)c;(void)d;
    atomic_fetch_add(&m->waiters,1);
    int r=pthread_mutex_lock(&m->mutex);
    atomic_fetch_sub(&m->waiters,1);
    return r;
}
static int KeReleaseMutex(KMUTEX *m,int wait)
{ (void)wait; return pthread_mutex_unlock(&m->mutex); }
static int InterlockedExchange(atomic_int *p,int n) { return atomic_exchange(p,n); }
/* Generated verbatim from the current owning platform source. */
#include "platform-bodies.inc"

static pthread_mutex_t gate=PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t changed=PTHREAD_COND_INITIALIZER;
static int callback_entered, callback_release, count, callback_unlocked;
static void callback(void *context,const struct apple_display_present_completion *e)
{
    PDIRECT_SESSION_RUN r=context;
    if (pthread_mutex_trylock(&r->Lock.mutex)==0) {
        callback_unlocked=1;
        pthread_mutex_unlock(&r->Lock.mutex);
    }
    pthread_mutex_lock(&gate);
    count++;
    callback_entered=(e->swap_id==17 && e->flip_timestamp_qpc==0);
    pthread_cond_broadcast(&changed);
    while (!callback_release) pthread_cond_wait(&changed,&gate);
    pthread_mutex_unlock(&gate);
}
static void other(void *c,const struct apple_display_present_completion *e)
{ (void)c;(void)e;abort(); }
static void *deliver(void *p) { J813sDeliver(p); return NULL; }
static atomic_int unregister_returned;
static void *unregister_callback(void *p)
{
    (void)p;
    NTSTATUS st=AppleDisplayDirectScanoutRegister(NULL,NULL);
    atomic_store(&unregister_returned,st==STATUS_SUCCESS ? 1 : -1);
    return NULL;
}
static void event17(J813S_RUN *r)
{
    r->External.active=1;
    r->External.current=1; /* exact completed surface remains retained */
    r->External.surfaces[0].token=1;
    r->External.event_ready=1;
    r->External.event.swap_id=17;
}
int main(void)
{
    J813S_RUN r={0}; pthread_t delivery, unregister;
    pthread_mutex_init(&r.Lock.mutex,NULL);
    pthread_mutex_init(&r.CallbackLock.mutex,NULL);
    J813sOwner=&r;
    CHECK(AppleDisplayDirectScanoutRegister(callback,&r)==STATUS_SUCCESS);
    CHECK(AppleDisplayDirectScanoutRegister(other,&r)==STATUS_DEVICE_BUSY);
    event17(&r);
    CHECK(pthread_create(&delivery,NULL,deliver,&r)==0);
    pthread_mutex_lock(&gate);
    while (!callback_entered) {
        struct timespec until; clock_gettime(CLOCK_REALTIME,&until); until.tv_sec+=5;
        CHECK(pthread_cond_timedwait(&changed,&gate,&until)==0);
    }
    pthread_mutex_unlock(&gate);
    CHECK(callback_unlocked && count==1);
    CHECK(pthread_create(&unregister,NULL,unregister_callback,NULL)==0);
    struct timespec start,now; clock_gettime(CLOCK_MONOTONIC,&start);
    while (atomic_load(&r.CallbackLock.waiters)==0) {
        sched_yield(); clock_gettime(CLOCK_MONOTONIC,&now);
        CHECK(now.tv_sec-start.tv_sec<5);
    }
    CHECK(atomic_load(&unregister_returned)==0);
    pthread_mutex_lock(&gate);callback_release=1;pthread_cond_broadcast(&changed);
    pthread_mutex_unlock(&gate);
    CHECK(pthread_join(delivery,NULL)==0 && pthread_join(unregister,NULL)==0);
    CHECK(atomic_load(&unregister_returned)==1 && r.ExternalCallback==NULL);
    event17(&r);J813sDeliver(&r);CHECK(count==1);
    CHECK(AppleDisplayDirectScanoutRegister(callback,&r)==STATUS_SUCCESS);
    r.Stopped=1;event17(&r);J813sDeliver(&r);CHECK(count==1);
    CHECK(AppleDisplayDirectScanoutRegister(other,&r)==STATUS_DEVICE_BUSY);
    CHECK(AppleDisplayDirectScanoutRegister(NULL,NULL)==STATUS_SUCCESS);
    CHECK(r.External.current==1 && r.External.surfaces[0].token==1);
    printf("{\"result\":\"PASS\",\"checks\":%u,\"actual_platform_bodies\":4,"
           "\"callback_outside_owner_lock\":true,\"unregister_drained\":true,"
           "\"stopped_mapping_retained\":true,\"windows_model\":true}\n",checks);
    return 0;
}
