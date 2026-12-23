/** @file
  Aurora CSM - Portable freestanding types and memory primitives.

  Dual-compiled for both AArch64 UEFI (Project Mu / CLANGPDB) and native host
  builds (AURORA_CSM_HOST) for E2E verification.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef AURORA_CSM_TYPES_H_
#define AURORA_CSM_TYPES_H_

#ifdef AURORA_CSM_HOST

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <string.h>
#include <stdio.h>
#include <stdarg.h>

typedef uint8_t   CSM_U8;
typedef uint16_t  CSM_U16;
typedef uint32_t  CSM_U32;
typedef uint64_t  CSM_U64;
typedef int8_t    CSM_S8;
typedef int16_t   CSM_S16;
typedef int32_t   CSM_S32;
typedef int64_t   CSM_S64;
typedef size_t    CSM_SIZE;
typedef bool      CSM_BOOL;

#define CSM_TRUE  true
#define CSM_FALSE false

static inline void CsmZeroMem(void *Dst, CSM_SIZE Len) { memset(Dst, 0, Len); }
static inline void CsmCopyMem(void *Dst, const void *Src, CSM_SIZE Len) { memcpy(Dst, Src, Len); }
static inline void CsmMoveMem(void *Dst, const void *Src, CSM_SIZE Len) { memmove(Dst, Src, Len); }
static inline int  CsmCmpMem(const void *A, const void *B, CSM_SIZE Len) { return memcmp(A, B, Len); }
static inline void CsmSetMem(void *Dst, CSM_U8 Val, CSM_SIZE Len) { memset(Dst, Val, Len); }

#else  // UEFI Project Mu build

#include <Uefi.h>
#include <Library/BaseLib.h>
#include <Library/BaseMemoryLib.h>
#include <Library/DebugLib.h>

typedef UINT8    CSM_U8;
typedef UINT16   CSM_U16;
typedef UINT32   CSM_U32;
typedef UINT64   CSM_U64;
typedef INT8     CSM_S8;
typedef INT16    CSM_S16;
typedef INT32    CSM_S32;
typedef INT64    CSM_S64;
typedef UINTN    CSM_SIZE;
typedef BOOLEAN  CSM_BOOL;

#define CSM_TRUE  TRUE
#define CSM_FALSE FALSE

static inline void CsmZeroMem(void *Dst, CSM_SIZE Len) { ZeroMem(Dst, Len); }
static inline void CsmCopyMem(void *Dst, const void *Src, CSM_SIZE Len) { CopyMem(Dst, Src, Len); }
static inline void CsmMoveMem(void *Dst, const void *Src, CSM_SIZE Len) { CopyMem(Dst, Src, Len); }
static inline int  CsmCmpMem(const void *A, const void *B, CSM_SIZE Len) { return (int)CompareMem(A, B, Len); }
static inline void CsmSetMem(void *Dst, CSM_U8 Val, CSM_SIZE Len) { SetMem(Dst, Len, Val); }

#endif  // AURORA_CSM_HOST

#define CSM_ALIGN_UP(v, a)    (((v) + ((a) - 1)) & ~((a) - 1))
#define CSM_ALIGN_DOWN(v, a)  ((v) & ~((a) - 1))
#define CSM_MIN(a, b)         ((a) < (b) ? (a) : (b))
#define CSM_MAX(a, b)         ((a) > (b) ? (a) : (b))
#define CSM_BIT(n)            (1ULL << (n))

#if defined(__GNUC__) || defined(__clang__)
#define CSM_PACKED            __attribute__((packed))
#define CSM_ALIGNED(n)        __attribute__((aligned(n)))
#define CSM_LIKELY(x)         __builtin_expect(!!(x), 1)
#define CSM_UNLIKELY(x)       __builtin_expect(!!(x), 0)
#else
#define CSM_PACKED
#define CSM_ALIGNED(n)
#define CSM_LIKELY(x)         (x)
#define CSM_UNLIKELY(x)       (x)
#endif

static inline CSM_U16 CsmReadLe16(const void *P) {
  const CSM_U8 *B = (const CSM_U8 *)P;
  return (CSM_U16)((CSM_U16)B[0] | ((CSM_U16)B[1] << 8));
}

static inline CSM_U32 CsmReadLe32(const void *P) {
  const CSM_U8 *B = (const CSM_U8 *)P;
  return (CSM_U32)B[0] | ((CSM_U32)B[1] << 8) | ((CSM_U32)B[2] << 16) | ((CSM_U32)B[3] << 24);
}

static inline CSM_U64 CsmReadLe64(const void *P) {
  return (CSM_U64)CsmReadLe32(P) | ((CSM_U64)CsmReadLe32((const CSM_U8 *)P + 4) << 32);
}

static inline void CsmWriteLe16(void *P, CSM_U16 V) {
  CSM_U8 *B = (CSM_U8 *)P;
  B[0] = (CSM_U8)(V & 0xFFu);
  B[1] = (CSM_U8)((V >> 8) & 0xFFu);
}

static inline void CsmWriteLe32(void *P, CSM_U32 V) {
  CSM_U8 *B = (CSM_U8 *)P;
  B[0] = (CSM_U8)(V & 0xFFu);
  B[1] = (CSM_U8)((V >> 8) & 0xFFu);
  B[2] = (CSM_U8)((V >> 16) & 0xFFu);
  B[3] = (CSM_U8)((V >> 24) & 0xFFu);
}

static inline void CsmWriteLe64(void *P, CSM_U64 V) {
  CsmWriteLe32(P, (CSM_U32)(V & 0xFFFFFFFFULL));
  CsmWriteLe32((CSM_U8 *)P + 4, (CSM_U32)(V >> 32));
}

static inline CSM_SIZE CsmStrLen(const char *S) {
  CSM_SIZE N = 0;
  if (!S) return 0;
  while (S[N]) N++;
  return N;
}

static inline void CsmStrCopy(char *Dst, CSM_SIZE Cap, const char *Src) {
  CSM_SIZE I = 0;
  if (!Dst || Cap == 0) return;
  if (Src) {
    while (I + 1 < Cap && Src[I]) {
      Dst[I] = Src[I];
      I++;
    }
  }
  Dst[I] = '\0';
}

#endif  // AURORA_CSM_TYPES_H_
