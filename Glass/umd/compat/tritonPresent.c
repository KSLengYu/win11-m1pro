/* SPDX-License-Identifier: MIT
 *
 * Aurora present-seam implementation.  See compat/tritonPresent.h.
 */

#include "tritonPresent.h"
#include "tritonFirstDraw.h"
#include "tritonKif.h"
#include "triton_log.h"
#include "agxw_contract.h"

/* The USC window base the Vulkan driver gives its own VA-interlock context on
 * 42-bit VA AGX adapters (G15C / G17G+): dev->shader_base, chosen from the chip
 * identity. The unified kernel profile admits only a 4 GiB aligned window from
 * its driver base up and outside the driver range; AGXW_VM_USER_START is
 * refused there. */
/* drivers/AppleAgxWddm/core/agxw_agreement.h, section 3. */
#define TRITON_42BIT_USC_EXEC_BASE AGXW_42BIT_USC_EXEC_BASE

/* usc_exec_base for the present context, from the kernel's own adapter
 * identity, asked the way the Vulkan driver's bridge asks it (the adapter's
 * QueryAdapterInfoCb with struct agxw_adapter_identity). G15+ -> the 42-bit VA
 * window above; anything else, or no usable answer -> AGXW_VM_USER_START (G14). */
static uint64_t
tritonPresentUscBase(PTRITON_DEVICE pD)
{
    static LONG logged;
    struct agxw_adapter_identity identity;
    D3DDDICB_QUERYADAPTERINFO query;
    HRESULT hr = E_FAIL;
    BOOL valid;

    memset(&identity, 0, sizeof(identity));
    memset(&query, 0, sizeof(query));
    query.pPrivateDriverData = &identity;
    query.PrivateDriverDataSize = sizeof(identity);
    if (pD->pAdapter != NULL && pD->pAdapter->query_adapter_info != NULL &&
        pD->pAdapter->hRTAdapter.handle != NULL)
        hr = pD->pAdapter->query_adapter_info(pD->pAdapter->hRTAdapter.handle,
                                              &query);
    valid = SUCCEEDED(hr) && identity.magic == AGXW_ADAPTER_IDENTITY_MAGIC &&
            identity.version == AGXW_ADAPTER_IDENTITY_VERSION &&
            identity.struct_size == sizeof(identity);
    if (InterlockedIncrement(&logged) <= 3)
        tritonFdLog("present-context: identity hr=0x%08lx valid=%u "
                    "chip=0x%04x G%u%c rev=0x%02x", (unsigned long)hr,
                    valid ? 1u : 0u, identity.chip_id, identity.gpu_generation,
                    identity.gpu_variant >= 0x20u &&
                            identity.gpu_variant < 0x7fu
                        ? (char)identity.gpu_variant : '?',
                    identity.gpu_revision);
    return valid && identity.gpu_generation >= 15u ? TRITON_42BIT_USC_EXEC_BASE
                                                   : AGXW_VM_USER_START;
}

unsigned
tritonAdapterGpuGeneration(PTRITON_ADAPTER pAdapter)
{
    struct agxw_adapter_identity identity;
    D3DDDICB_QUERYADAPTERINFO query;

    if (pAdapter == NULL || pAdapter->query_adapter_info == NULL ||
        pAdapter->hRTAdapter.handle == NULL)
        return 0u;
    memset(&identity, 0, sizeof(identity));
    memset(&query, 0, sizeof(query));
    query.pPrivateDriverData = &identity;
    query.PrivateDriverDataSize = sizeof(identity);
    if (FAILED(pAdapter->query_adapter_info(pAdapter->hRTAdapter.handle,
                                            &query)) ||
        identity.magic != AGXW_ADAPTER_IDENTITY_MAGIC ||
        identity.version != AGXW_ADAPTER_IDENTITY_VERSION ||
        identity.struct_size != sizeof(identity))
        return 0u;
    return identity.gpu_generation;
}

void
tritonPresentLookIdentity(PTRITON_DEVICE pD)
{
    static LONG once;

    if (pD != NULL && InterlockedExchange(&once, 1) == 0)
        tritonFdLog("present-context (look-only): base would be 0x%llx",
                    (unsigned long long)tritonPresentUscBase(pD));
}

static BOOL
tritonQueryHwSchEnabled(void)
{
    static LONG queried;
    static BOOL cached;

    if (InterlockedCompareExchange(&queried, 1, 0) != 0)
        return cached;

    typedef LONG (APIENTRY *PFN_ENUM2)(void *);
    typedef LONG (APIENTRY *PFN_QAI)(void *);
    typedef LONG (APIENTRY *PFN_CLOSE)(void *);
    struct tr_adapterinfo {
        UINT hAdapter;
        LUID AdapterLuid;
        UINT NumOfSources;
        BOOL bPrecisePresentRegionsPreferred;
    };
    struct tr_enum2 {
        UINT NumAdapters;
        struct tr_adapterinfo *pAdapters;
    };
    struct tr_qai {
        UINT hAdapter;
        INT Type;
        void *pPrivateDriverData;
        UINT PrivateDriverDataSize;
    };
    struct tr_close {
        UINT hAdapter;
    };

    HMODULE gdi = GetModuleHandleW(L"gdi32.dll");
    PFN_ENUM2 pEnum2 = gdi ? (PFN_ENUM2)(void *)GetProcAddress(gdi, "D3DKMTEnumAdapters2") : NULL;
    PFN_QAI pQai = gdi ? (PFN_QAI)(void *)GetProcAddress(gdi, "D3DKMTQueryAdapterInfo") : NULL;
    PFN_CLOSE pClose = gdi ? (PFN_CLOSE)(void *)GetProcAddress(gdi, "D3DKMTCloseAdapter") : NULL;
    if (pEnum2 && pQai && pClose) {
        struct tr_enum2 e = { 0, NULL };
        if (pEnum2(&e) >= 0 && e.NumAdapters > 0 && e.NumAdapters <= 64) {
            struct tr_adapterinfo *infos = (struct tr_adapterinfo *)calloc(e.NumAdapters, sizeof(*infos));
            if (infos) {
                e.pAdapters = infos;
                if (pEnum2(&e) >= 0) {
                    for (UINT i = 0; i < e.NumAdapters; i++) {
                        UINT adapterType = 0;
                        struct tr_qai tq = { infos[i].hAdapter, 15 /* ADAPTERTYPE */, &adapterType, sizeof(adapterType) };
                        if (pQai(&tq) >= 0 && (adapterType & 1u) != 0u &&
                            (adapterType & 4u) == 0u && (adapterType & 64u) == 0u) {
                            UINT w27 = 0;
                            struct tr_qai wq = { infos[i].hAdapter, 70 /* WDDM_2_7_CAPS */, &w27, sizeof(w27) };
                            LONG st = pQai(&wq);
                            BOOL sup = (st >= 0) && ((w27 & 1u) != 0u);
                            BOOL en = (st >= 0) && ((w27 & 2u) != 0u);
                            tritonFdLog("present-context: WDDM27 adapter=0x%x st=0x%08lx raw=0x%x HwSchSupported=%u HwSchEnabled=%u",
                                        infos[i].hAdapter, (unsigned long)st, w27, sup ? 1u : 0u, en ? 1u : 0u);
                            if (en)
                                cached = TRUE;
                        }
                        if (infos[i].hAdapter) {
                            struct tr_close ca = { infos[i].hAdapter };
                            pClose(&ca);
                        }
                    }
                }
                free(infos);
            }
        }
    }
    return cached;
}

void
tritonPresentEnsureKernelContext(PTRITON_DEVICE pD)
{
    static LONG attempts;
    static LONG cb_logged;
    D3DDDICB_CREATECONTEXTVIRTUAL cc;
    struct agxw_context_private private_data;
    HRESULT hr;
    BOOL hwSchEnabled;

    if (pD == NULL || pD->hKMContext != NULL)
        return;                         /* idempotent */
    if (pD->KTCallbacks.pfnCreateContextVirtualCb == NULL)
        return;

    if (InterlockedExchange(&cb_logged, 1) == 0) {
        tritonFdLog("present-context: hwq callbacks "
                    "CreateHwQueue=%p DestroyHwQueue=%p SubmitCommandToHwQueue=%p "
                    "SubmitWaitHwQueue=%p SubmitSignalHwQueue=%p",
                    (void *)pD->KTCallbacks.pfnCreateHwQueueCb,
                    (void *)pD->KTCallbacks.pfnDestroyHwQueueCb,
                    (void *)pD->KTCallbacks.pfnSubmitCommandToHwQueueCb,
                    (void *)pD->KTCallbacks.pfnSubmitWaitForSyncObjectsToHwQueueCb,
                    (void *)pD->KTCallbacks.pfnSubmitSignalSyncObjectsToHwQueueCb);
    }
    hwSchEnabled = tritonQueryHwSchEnabled();

    /* Taken under the HCONTEXT-domain lock for the same reason the teardown
     * in the DDI layer is: the runtime requires that nothing else drive
     * pfnPresentCb on this handle while it is being created or destroyed. */
    if (pD->presentLockInit)
        EnterCriticalSection(&pD->kmCtxLock);

    if (pD->hKMContext == NULL) {       /* re-check under the lock */
        memset(&cc, 0, sizeof cc);
        memset(&private_data, 0, sizeof(private_data));
        private_data.version = AGXW_CONTEXT_PRIVATE_VERSION;
        private_data.struct_size = sizeof(private_data);
        private_data.priority = AGXW_PRIORITY_MEDIUM;
        private_data.flags = AGXW_CONTEXT_PRIVATE_FLAG_VA_INTERLOCK;
        private_data.usc_exec_base = tritonPresentUscBase(pD);
        /* Present itself has no AGX command queue.  A VM-only virtual context
         * supplies the scheduler HCONTEXT without allocating another firmware
         * WorkQueue or pretending the empty flip packet executes GPU work. */
        cc.NodeOrdinal = 0u;
        cc.EngineAffinity = 1u;
        cc.pPrivateDriverData = &private_data;
        cc.PrivateDriverDataSize = sizeof(private_data);
        if (hwSchEnabled && pD->KTCallbacks.pfnCreateHwQueueCb != NULL)
            cc.Flags.HwQueueSupported = 1u;

        hr = pD->KTCallbacks.pfnCreateContextVirtualCb(pD->hRTDevice.handle,
                                                       &cc);
        if (InterlockedIncrement(&attempts) <= 3 || SUCCEEDED(hr))
            tritonFdLog("present-context: create usc_exec_base=0x%llx hwqFlag=%u hr=0x%08lx "
                        "%s hContext=%p", (unsigned long long)private_data.usc_exec_base,
                        (unsigned)cc.Flags.HwQueueSupported,
                        (unsigned long)hr, SUCCEEDED(hr) ? "created" : "REFUSED",
                        SUCCEEDED(hr) ? (void *)cc.hContext : NULL);
        if (SUCCEEDED(hr)) {
            pD->hKMContext = cc.hContext;
            if (cc.Flags.HwQueueSupported && pD->KTCallbacks.pfnCreateHwQueueCb != NULL) {
                D3DDDICB_CREATEHWQUEUE chq;
                memset(&chq, 0, sizeof(chq));
                chq.hHwContext = cc.hContext;
                HRESULT hqHr = pD->KTCallbacks.pfnCreateHwQueueCb(pD->hRTDevice.handle, &chq);
                tritonFdLog("present-context: CreateHwQueue hr=0x%08lx hHwQueue=%p",
                            (unsigned long)hqHr, SUCCEEDED(hqHr) ? (void *)chq.hHwQueue : NULL);
                if (SUCCEEDED(hqHr)) {
                    pD->hKMHwQueue = chq.hHwQueue;
                    pD->HwSchEnabled = TRUE;
                }
            }
            TR_LOG("present: VM-only kernel context created lazily (node 0)");
        } else {
            /* Leave hKMContext NULL: the DDI layer treats that as "present
             * unavailable, rendering still works", which is the correct
             * degradation and is why this is not fatal. */
            TR_LOG("present: pfnCreateContextCb failed; present disabled");
        }
    }

    if (pD->presentLockInit)
        LeaveCriticalSection(&pD->kmCtxLock);

    /* KIF probe, STANDARD mode: this call site is proven safe for kernel-
     * object creation on hardware (the present context above), runs once per
     * process, and only when the kif-probe.on gate file exists.  Outside the
     * kmCtxLock: the probe touches none of the present state. */
    tritonKifMaybeProbeStandard(pD);
}
