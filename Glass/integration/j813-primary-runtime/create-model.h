/* SPDX-License-Identifier: MIT */
/* Modeled runtime callbacks, bridge and backend for the create-path case. Every allocation the user-mode
 * driver requests through pfnAllocateCb, and every flag set it hands the runtime-device bridge, is recorded.
 * Backend textures are linear only when the create asked for TRITON_D3D11_MISC_LINEAR_EXPORT; otherwise
 * they measure with no row pitch, as an optimally tiled image would. */
#define OBS_MAX 16
static struct {
    unsigned allocate_flags[OBS_MAX], allocate_primary[OBS_MAX], allocate_count;
    unsigned bridge_set, bridge_clear, bridge_info, bridge_calls;
    unsigned long long bridge_reserved;
    unsigned texture_misc[OBS_MAX], texture_count;
} obs;
static int bridge_mode;
static unsigned long long bridge_size;
static ID3D11Texture2D textures[OBS_MAX];

static HRESULT allocate_effect(HANDLE h, D3DDDICB_ALLOCATE *a)
{
    (void)h;
    for (UINT i = 0; i < a->NumAllocations; i++) {
        const struct agxw_alloc_private *p = a->pAllocationInfo2[i].pPrivateDriverData;
        assert(p != NULL && a->pAllocationInfo2[i].PrivateDriverDataSize == sizeof(*p));
        assert(obs.allocate_count < OBS_MAX);
        obs.allocate_primary[obs.allocate_count] = a->pAllocationInfo2[i].Flags.Primary;
        obs.allocate_flags[obs.allocate_count++] = p->flags;
        a->pAllocationInfo2[i].hAllocation = 0x123u + i;
    }
    a->hKMResource = 0x456u;
    return S_OK;
}
static HRESULT deallocate_effect(HANDLE h, D3DDDICB_DEALLOCATE *a) { (void)h; (void)a; return S_OK; }
static unsigned runtime_deallocations;
static void tritonDeallocateRuntimeResource(PTRITON_DEVICE d, HANDLE h, UINT a) { (void)d; (void)h; (void)a; runtime_deallocations++; }
/* Backend behaviour for linear images (create-linear-e2e.c varies these; create-e2e.c keeps the defaults):
 * backend_linear 0 = the backend cannot give a linear image even when asked; backend_pitch_pad adds bytes to
 * each linear row, as a backend whose row alignment differs from the contract's would. */
static int backend_linear = 1;
static unsigned backend_pitch_pad;

static ID3D11Texture2D *new_texture(const D3D11_TEXTURE2D_DESC *x)
{
    assert(obs.texture_count < OBS_MAX);
    ID3D11Texture2D *t = &textures[obs.texture_count];
    obs.texture_misc[obs.texture_count++] = x->MiscFlags;
    *t = (ID3D11Texture2D){.refs = 1, .width = x->Width, .height = x->Height, .misc = x->MiscFlags,
                           .linear = (x->MiscFlags & TRITON_D3D11_MISC_LINEAR_EXPORT) != 0u};
    return t;
}
static uint64_t round64k(uint64_t v);
/* The allocation a runtime-owned bridge texture gets: the backend's private data with the bridge's set/clear and
 * reserved word applied (Mesa agx_d3dkmt_bridge.c:590-600), validated by the contract as Mesa does (:600), then the
 * kernel's standard-primary test as ruled for S4: flags exactly PRIMARY|SHAREABLE|LINEAR_TIGHT (Memory.c:1877-1878 with
 * the bit), the standard descriptor in an A8R8G8B8/X8R8G8B8 format, size 64K-rounded width x 4 x height
 * (Memory.c:15136-15149). Returns 1 when the allocation would be created. */
static unsigned kernel_refusals;
static int kernel_standard_primary_admits(uint32_t flags, uint64_t reserved, uint64_t size)
{
    struct agxw_alloc_private p = {.version = AGXW_ALLOC_PRIVATE_VERSION, .struct_size = sizeof(p), .size = size,
                                   .flags = flags, .align_log2 = AGXW_WDDM_LARGE_PAGE_BITS, .reserved = reserved};
    uint32_t w, h, f;
    if (agxw_alloc_private_validate(&p, sizeof(p)) != 0)
        return 0;
    if (flags != (AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE | CASE_LINEAR_TIGHT))
        return 0;
    if (agxw_standard_desc_unpack(reserved, &w, &h, &f) != 0 || w == 0u || h == 0u ||
        (f != D3DDDIFMT_A8R8G8B8 && f != D3DDDIFMT_X8R8G8B8))
        return 0;
    return size == round64k((uint64_t)w * 4u * h);
}
static HRESULT ID3D11Device1_CreateTexture2D(ID3D11Device1 *d, const D3D11_TEXTURE2D_DESC *x,
                                             const void *init, ID3D11Texture2D **out)
{
    (void)d; (void)init;
    if (bridge_mode && obs.bridge_calls != 0u && obs.bridge_info == 1u &&
        (x->MiscFlags & TRITON_D3D11_MISC_RUNTIME_RESOURCE) != 0u &&
        !kernel_standard_primary_admits(obs.bridge_set & ~obs.bridge_clear, obs.bridge_reserved, bridge_size)) {
        kernel_refusals++;
        *out = NULL;
        return E_FAIL;
    }
    /* DXVK's linear-export contract (gpu/dxvk-port/patches/0005, as relaxed by 0007 for runtime-owned
     * resources): a linear image must be render-target capable, one 2D subresource, DEFAULT usage. */
    if ((x->MiscFlags & TRITON_D3D11_MISC_LINEAR_EXPORT) != 0u &&
        ((x->BindFlags & D3D11_BIND_RENDER_TARGET) == 0u || x->MipLevels != 1u || x->ArraySize != 1u ||
         x->SampleDesc.Count != 1u || x->Usage != D3D11_USAGE_DEFAULT || x->CPUAccessFlags != 0u)) {
        *out = NULL;
        return E_INVALIDARG;
    }
    *out = new_texture(x);
    return S_OK;
}
static void ID3D11Texture2D_Release(ID3D11Texture2D *t) { assert(t->refs); t->refs--; }
static uint64_t round64k(uint64_t v) { return (v + AGXW_WDDM_LARGE_PAGE_MASK) & ~(uint64_t)AGXW_WDDM_LARGE_PAGE_MASK; }
static BOOL tritonMeasureTextureObject(PTRITON_DEVICE d, ID3D11Texture2D *t, uint64_t *size,
                                       TRITON_VK_SUBRESOURCE_LAYOUT *l)
{
    (void)d;
    uint64_t row = t->linear && backend_linear ? (uint64_t)t->width * 4u + backend_pitch_pad : 0u;
    uint64_t bytes = row ? row * t->height : (uint64_t)t->width * 4u * t->height;
    *size = bytes;
    *l = (TRITON_VK_SUBRESOURCE_LAYOUT){.size = bytes, .rowPitch = row};
    return TRUE;
}
static BOOL tritonMeasureExternalTexture(PTRITON_DEVICE d, const D3D11_TEXTURE2D_DESC *x, uint64_t *size,
                                         TRITON_VK_SUBRESOURCE_LAYOUT *l)
{
    (void)d;
    *size = round64k((uint64_t)x->Width * 4u * x->Height);
    if (l != NULL)
        *l = (TRITON_VK_SUBRESOURCE_LAYOUT){.size = *size};
    return TRUE;
}
static HRESULT tritonOpenLocalAllocationTexture(PTRITON_DEVICE d, const D3D11_TEXTURE2D_DESC *x,
                                                D3DKMT_HANDLE allocation, ID3D11Resource **out)
{
    (void)d; (void)allocation;
    *out = new_texture(x);
    return S_OK;
}
static HRESULT tritonOpenNtShareTexture(PTRITON_DEVICE d, const D3D11_TEXTURE2D_DESC *x,
                                        D3DKMT_HANDLE resource, ID3D11Resource **out)
{
    (void)d; (void)resource;
    *out = new_texture(x);
    return S_OK;
}
static int tritonBridgeBeginResource(struct triton_bridge_resource_scope *s, struct TRITON_DEVICE *pD, void *h,
                                     unsigned set, unsigned clear, unsigned long long reserved, unsigned info,
                                     unsigned vidpn, unsigned se, unsigned sset, unsigned sclear, unsigned sinfo,
                                     unsigned svidpn)
{
    (void)s; (void)pD; (void)h; (void)vidpn; (void)sset; (void)sclear; (void)sinfo; (void)svidpn;
    assert(se == 0u);
    obs.bridge_calls++;
    obs.bridge_reserved = reserved;
    obs.bridge_set = set;
    obs.bridge_clear = clear;
    obs.bridge_info = info;
    return bridge_mode ? 1 : 0;
}
static int tritonBridgeEndResource(struct triton_bridge_resource_scope *s, unsigned *km, unsigned *alloc,
                                   unsigned *secondary, unsigned long long *size)
{
    (void)s;
    *km = 0x456u;
    *alloc = 0x123u;
    *secondary = 0u;
    *size = bridge_size;
    return 1;
}
