/* SPDX-License-Identifier: MIT */
/*
 * The two allocator operators Microsoft's WDI TLV library asks its host for.
 *
 * WificxTLVGenParse.lib (WDK Lib/10.0.26100.0/km/ARM64/wlan/2.0) is otherwise
 * self-contained: llvm-nm over the archive shows every symbol it references is
 * either defined inside it or supplied by libcntpr.lib / bufferoverflowfastfailk.lib
 * (memcpy, memset, __chkstk, __security_push_cookie, __security_pop_cookie,
 * __GSHandlerCheck), EXCEPT these two C++ operators:
 *
 *     ??2@YAPEAX_K0@Z   operator new(size_t, unsigned __int64)
 *     ??3@YAXPEAX@Z     operator delete(void *)
 *
 * The declaration the library was compiled against is in the WDK's own
 * km/wlan/2.0/arrayofelements.hpp:
 *
 *     extern void * __cdecl operator new(size_t _Size,
 *                                        ULONG_PTR AllocationContext) throw();
 *
 * so this file must match that signature exactly or the mangled name will not
 * line up. This is the ONLY C++ translation unit in the driver, and it
 * deliberately contains nothing else: no static initializers, no exceptions, no
 * RTTI, no other C++ objects, so there is no C++ runtime dependency to satisfy.
 * Everything else that touches the TLV library is plain C, because
 * TlvGenerated_.hpp provides a C-visible "struct ArrayOfElementsOf..." twin for
 * every C++ ArrayOfElements<> member, with a C_ASSERT pinning the two layouts
 * together, and declares all the Generate and Parse entry points extern "C".
 *
 * AllocationContext is ignored. It exists so that wdiwifi.sys can charge these
 * allocations to an NDIS handle; we have no such handle and, more importantly,
 * FreeGenerated()/CleanupParsed*() call the single-argument operator delete,
 * which is given no context to free against. A fixed pool tag is therefore the
 * only scheme that can be symmetric. ExFreePool (rather than
 * ExFreePoolWithTag) is used for the same reason.
 */

#include <ntddk.h>

/* Must match APPLE_BCM_WIFI_POOL_TAG in AppleBcmWifi.h ('fWmB' = "BmWf"). It is
 * spelled out rather than included because pulling AppleBcmWifi.h in would drag
 * wdf.h into a C++ translation unit, and wdfrequest.h does not compile as C++
 * under clang-cl (it re-declares _WDF_REQUEST_TYPE without its fixed underlying
 * type, which is an error in C++ and only a warning in C). */
#define APPLE_BCM_WIFI_TLV_POOL_TAG 'fWmB'

void *__cdecl operator new(size_t Size, ULONG_PTR AllocationContext) throw()
{
    UNREFERENCED_PARAMETER(AllocationContext);
    /* A zero-byte request must still return a distinct freeable pointer: the
     * library treats NULL as NDIS_STATUS_RESOURCES. */
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, Size != 0 ? Size : 1,
                           APPLE_BCM_WIFI_TLV_POOL_TAG);
}

void *__cdecl operator new[](size_t Size, ULONG_PTR AllocationContext) throw()
{
    UNREFERENCED_PARAMETER(AllocationContext);
    return ExAllocatePool2(POOL_FLAG_NON_PAGED, Size != 0 ? Size : 1,
                           APPLE_BCM_WIFI_TLV_POOL_TAG);
}

void __cdecl operator delete(void *Pointer) throw()
{
    if (Pointer != NULL) {
        ExFreePool(Pointer);
    }
}

void __cdecl operator delete[](void *Pointer) throw()
{
    if (Pointer != NULL) {
        ExFreePool(Pointer);
    }
}

/* Sized deallocation forms. C++14 makes the compiler free to emit calls to
 * these instead of the unsized ones; providing them costs nothing and removes
 * a whole class of "links today, fails on a toolchain bump" surprise. */
void __cdecl operator delete(void *Pointer, size_t Size) throw()
{
    UNREFERENCED_PARAMETER(Size);
    if (Pointer != NULL) {
        ExFreePool(Pointer);
    }
}

void __cdecl operator delete[](void *Pointer, size_t Size) throw()
{
    UNREFERENCED_PARAMETER(Size);
    if (Pointer != NULL) {
        ExFreePool(Pointer);
    }
}
