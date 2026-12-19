/* SPDX-License-Identifier: MIT */
#pragma once
#define _POSIX_C_SOURCE 200809L
#include <assert.h>
#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <time.h>
#include <stdatomic.h>
#define __cdecl
#define __declspec(x)
#define CALLBACK
#define TRUE 1
#define FALSE 0
#define TLS_OUT_OF_INDEXES UINT32_MAX
#define INFINITE UINT32_MAX
#define TR_LOG(...) ((void)0)
typedef int BOOL;
typedef uint32_t DWORD;
typedef int32_t LONG;
typedef void *PVOID;
typedef pthread_mutex_t SRWLOCK;
#define SRWLOCK_INIT PTHREAD_MUTEX_INITIALIZER
static _Thread_local unsigned host_lock_depth;
static void AcquireSRWLockExclusive(SRWLOCK *p){assert(pthread_mutex_lock(p)==0);host_lock_depth++;}
static void ReleaseSRWLockExclusive(SRWLOCK *p){assert(host_lock_depth);host_lock_depth--;assert(pthread_mutex_unlock(p)==0);}
static void AcquireSRWLockShared(SRWLOCK *p){assert(pthread_mutex_lock(p)==0);host_lock_depth++;}
static void ReleaseSRWLockShared(SRWLOCK *p){ReleaseSRWLockExclusive(p);}
typedef struct {pthread_mutex_t lock;bool done;} INIT_ONCE,*PINIT_ONCE;
#define INIT_ONCE_STATIC_INIT {PTHREAD_MUTEX_INITIALIZER,false}
static BOOL InitOnceExecuteOnce(INIT_ONCE *p,BOOL (*fn)(PINIT_ONCE,PVOID,PVOID*),PVOID arg,PVOID *ctx){pthread_mutex_lock(&p->lock);if(!p->done)p->done=fn(p,arg,ctx);bool ok=p->done;pthread_mutex_unlock(&p->lock);return ok;}
static pthread_key_t host_tls[16];
static unsigned host_tls_count;
static bool host_tls_fail;
static DWORD TlsAlloc(void){assert(host_tls_count<16);unsigned n=host_tls_count++;assert(pthread_key_create(&host_tls[n],NULL)==0);return n;}
static PVOID TlsGetValue(DWORD i){return pthread_getspecific(host_tls[i]);}
static BOOL TlsSetValue(DWORD i,PVOID p){if(host_tls_fail){host_tls_fail=false;return FALSE;}return pthread_setspecific(host_tls[i],p)==0;}
static LONG InterlockedCompareExchange(volatile LONG *p,LONG value,LONG compare){__atomic_compare_exchange_n(p,&compare,value,false,__ATOMIC_SEQ_CST,__ATOMIC_SEQ_CST);return compare;}
static LONG InterlockedIncrement(volatile LONG *p){return __atomic_add_fetch(p,1,__ATOMIC_SEQ_CST);}
static LONG InterlockedDecrement(volatile LONG *p){return __atomic_sub_fetch(p,1,__ATOMIC_SEQ_CST);}
static LONG InterlockedExchange(volatile LONG *p,LONG v){return __atomic_exchange_n(p,v,__ATOMIC_SEQ_CST);}
static void Sleep(DWORD ms){assert(host_lock_depth==0);struct timespec ts={ms/1000,(long)(ms%1000)*1000000};nanosleep(&ts,NULL);}
static DWORD GetEnvironmentVariableA(const char *n,char *out,DWORD size){const char *v=getenv(n);if(!v)return 0;size_t len=strlen(v);if(size>len)memcpy(out,v,len+1);return (DWORD)len;}
#include "agxw_bridge_ddi.h"
typedef pfn_agxw_queryadapterinfo PFND3DDDI_QUERYADAPTERINFOCB;
typedef struct agxw_ddi_devicecallbacks D3DDDI_DEVICECALLBACKS;
struct TRITON_ADAPTER {struct {void *handle;} hRTAdapter;PFND3DDDI_QUERYADAPTERINFOCB query_adapter_info;};
struct TRITON_DEVICE {struct {void *handle;} hRTDevice;struct TRITON_ADAPTER *pAdapter;D3DDDI_DEVICECALLBACKS KTCallbacks;};
static void agx_bridge_valog(const char *fmt,...){(void)fmt;}

typedef struct {pthread_cond_t cv;bool ready;} CONDITION_VARIABLE;
static pthread_mutex_t host_cv_init=PTHREAD_MUTEX_INITIALIZER;
static void host_cond_init(CONDITION_VARIABLE *p){pthread_mutex_lock(&host_cv_init);if(!p->ready){assert(pthread_cond_init(&p->cv,NULL)==0);p->ready=true;}pthread_mutex_unlock(&host_cv_init);}
static void WakeAllConditionVariable(CONDITION_VARIABLE *p){host_cond_init(p);pthread_cond_broadcast(&p->cv);}
static BOOL SleepConditionVariableSRW(CONDITION_VARIABLE *p,SRWLOCK *lock,DWORD timeout,unsigned flags){(void)flags;assert(timeout==INFINITE && host_lock_depth==1);host_cond_init(p);host_lock_depth--;int ret=pthread_cond_wait(&p->cv,lock);host_lock_depth++;return ret==0;}
static DWORD GetCurrentThreadId(void){static atomic_uint next=1;static _Thread_local unsigned tid;if(!tid)tid=atomic_fetch_add(&next,1);return tid;}
