/* SPDX-License-Identifier: MIT */
/*
 * m6_platform.h: kernel headers for m6input.sys.
 * Default: our hand-written m6_km.h + m6_hid.h (no WDK on this Mac).
 * -DM6_USE_WDK: the WDK's own headers (not distributed here).
 */
#ifndef M6_PLATFORM_H
#define M6_PLATFORM_H

#ifdef M6_USE_WDK
#include <wdm.h>
#include <hidport.h>
#define M6_CONST_USTR(s) RTL_CONSTANT_STRING(s)
#else
#include "m6_km.h"
#include "m6_hid.h"
#endif

/* Interlocked helpers as compiler atomics (inline LDADD/SWP or LL/SC). */
#define InterlockedIncrementM6(p) __atomic_add_fetch((p), 1, __ATOMIC_SEQ_CST)
#define InterlockedExchangeM6(p, v) __atomic_exchange_n((p), (v), __ATOMIC_SEQ_CST)
#define memcpy(d, s, n) __builtin_memcpy((d), (s), (n))
#define memset(d, c, n) __builtin_memset((d), (c), (n))

#endif
