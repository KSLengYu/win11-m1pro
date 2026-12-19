/* SPDX-License-Identifier: MIT */
/* R28: a failed measurement fails the DDI create itself and leaves no handle reachable.
 * run-create.py wraps two verbatim pieces of the real tritonCreateResource (the resource setup, tritonResource.c:1851-1866,
 * and the external-memory block, :1876-1928) as outer_create(), with usage/bind/misc given directly (the
 * allocation-pair probe gate at :1868-1875 is not exercised). Every primary shape runs through the bridge against an
 * exact, a padded and a no-linear backend. */
static HRESULT runtime_error;
static unsigned set_error_calls, device_holds;
static void tritonSetError(PTRITON_DEVICE d, HRESULT h) { (void)d; runtime_error = h; set_error_calls++; }
static void tritonResourceHoldDevice(PTRITON_DEVICE d, PTRITON_RESOURCE r) { (void)d; (void)r; device_holds++; }

struct oshape {
    const char *name;
    UINT width, height;
    DXGI_FORMAT format;
    UINT bind, bind11;
    int standard_format;
};
static const struct oshape oshapes[] = {
    {"flip-buffer", 2560, 1664, DXGI_FORMAT_B8G8R8A8_UNORM, D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET,
     D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 1},
    {"flip-buffer-bgrx", 2560, 1664, DXGI_FORMAT_B8G8R8X8_UNORM, D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET,
     D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 1},
    {"flip-buffer-3024", 3024, 1964, DXGI_FORMAT_B8G8R8A8_UNORM, D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET,
     D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 1},
    {"blt-primary", 2560, 1664, DXGI_FORMAT_B8G8R8A8_UNORM, D3D10_DDI_BIND_PRESENT, D3D11_BIND_SHADER_RESOURCE, 1},
    {"primary-rgba", 2560, 1664, DXGI_FORMAT_R8G8B8A8_UNORM, D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET,
     D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE, 0},
};

int main(void)
{
    static const char *const bnames[] = {"exact", "padded", "no-linear"};
    unsigned violations = 0, refused = 0, created = 0;

    for (size_t i = 0; i < sizeof(oshapes) / sizeof(oshapes[0]); i++) {
        for (int b = 0; b < 3; b++) {
            const struct oshape *s = &oshapes[i];
            ID3D11Device1 backend = {.refs = 1};
            TRITON_DEVICE dev = {.pDev1 = &backend, .hRTDevice = {(void *)0x11},
                                 .KTCallbacks = {allocate_effect, deallocate_effect}};
            D3D10DDI_MIPINFO mip = {s->width, s->height, 1, s->width, s->height, 1};
            DXGI_DDI_PRIMARY_DESC primary = {
                .VidPnSourceId = 0,
                .ModeDesc = {s->width, s->height, s->format, {60, 1}, DXGI_DDI_MODE_SCANLINE_ORDER_PROGRESSIVE,
                             DXGI_DDI_MODE_ROTATION_IDENTITY, 0}};
            D3D11DDIARG_CREATERESOURCE args = {
                .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D, .Usage = D3D11_USAGE_DEFAULT,
                .BindFlags = s->bind, .Format = s->format, .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
                .pPrimaryDesc = &primary};
            TRITON_RESOURCE r;
            int declined = 0, expect_created;
            const char *why = NULL;
            unsigned live_textures = 0;

            memset(&obs, 0, sizeof(obs));
            memset(textures, 0, sizeof(textures));
            memset(&r, 0xa5, sizeof(r));               /* stale bytes: the real setup must clear them */
            runtime_deallocations = set_error_calls = device_holds = 0;
            runtime_error = S_OK;
            bridge_mode = 1;
            backend_linear = b != 2;
            backend_pitch_pad = b == 1 ? 64u : 0u;
            bridge_size = round64k((uint64_t)(s->width * 4u + backend_pitch_pad) * s->height);
            outer_create(&dev, &args, (D3D10DDI_HRTRESOURCE){(void *)0x22}, &r, D3D11_USAGE_DEFAULT, 0u, s->bind11, 0u,
                         &declined);
            for (unsigned k = 0; k < obs.texture_count; k++)
                live_textures += textures[k].refs != 0u;
            expect_created = s->standard_format && b == 0;
            if (declined)
                why = "fell through to the ordinary create";
            else if (expect_created) {
                created++;
                if (set_error_calls != 0u || device_holds != 1u || r.pResource == NULL || r.hKMAllocation != 0x123u)
                    why = "a measured standard primary was not created";
            } else {
                refused++;
                if (set_error_calls != 1u || runtime_error != E_OUTOFMEMORY)
                    why = "the failed measurement did not fail the create (no E_OUTOFMEMORY to pfnSetErrorCb)";
                else if (device_holds != 0u)
                    why = "a refused create took the device hold";
                else if (r.pResource != NULL || r.hKMResource != 0u || r.hKMAllocation != 0u ||
                         r.hAllocationRTResource.handle != NULL)
                    why = "a refused create left a handle in the resource";
                else if (live_textures != 0u)
                    why = "a refused create kept a backend texture";
                else if (runtime_deallocations != (obs.bridge_calls ? 1u : 0u))
                    why = "the runtime allocation was not retired exactly once";
            }
            printf("%s shape=%s backend=%s set_error=%u error=0x%08x holds=%u resource=%p km=%u alloc=%u"
                   " deallocations=%u live_textures=%u%s%s\n", why ? "VIOLATION" : "PASS", s->name, bnames[b],
                   set_error_calls, (unsigned)runtime_error, device_holds, (void *)r.pResource, r.hKMResource,
                   r.hKMAllocation, runtime_deallocations, live_textures, why ? ": " : "", why ? why : "");
            violations += why != NULL;
        }
    }
    printf("SUMMARY cases=%u created=%u refused=%u violations=%u\n", created + refused, created, refused, violations);
    if (violations || created != 4u || refused != 11u) {
        printf("RESULT RED a refused standard primary escapes as a created resource\n");
        return 4;
    }
    printf("RESULT PASS checks=%u\n", created + refused);
    return 0;
}
