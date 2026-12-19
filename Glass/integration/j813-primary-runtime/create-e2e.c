/* SPDX-License-Identifier: MIT */
/* Create-path primary kind (R23): drive the real tritonCreateAliasedTexture2D over the swap-chain and
 * shared-texture shapes, with and without the runtime-device bridge, and require that no allocation the
 * user-mode driver requests, and no flag set it hands the bridge, carries DIRECT_SCANOUT or NO_CPU_MAP.
 * Positive controls keep the case from passing vacuously: through the bridge (the only reachable path) every
 * flip-buffer shape must still be created as a standard PRIMARY|SHAREABLE primary; the unreachable non-bridge
 * path must ask for a standard primary and refuse it, as before. OBS lines record whether the texture asked
 * for a linear layout (R24). */
struct shape {
    const char *name;
    UINT width, height;
    DXGI_FORMAT format;
    UINT bind, misc11, bind11;
    int primary;
    UINT mode_w, mode_h;
    DXGI_FORMAT mode_fmt;
    UINT pflags, vidpn, rotation;
    int flip;
};
#define BGRA DXGI_FORMAT_B8G8R8A8_UNORM
#define PR (D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET)
#define PR11 (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)
static const struct shape shapes[] = {
    {"flip-buffer", 2560, 1664, BGRA, PR, 0, PR11, 1, 2560, 1664, BGRA, 0, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-srgb", 2560, 1664, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, PR, 0, PR11, 1, 2560, 1664,
     DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 0, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-bgrx", 2560, 1664, DXGI_FORMAT_B8G8R8X8_UNORM, PR, 0, PR11, 1, 2560, 1664,
     DXGI_FORMAT_B8G8R8X8_UNORM, 0, 0, DXGI_DDI_MODE_ROTATION_UNSPECIFIED, 1},
    {"flip-buffer-optional", 2560, 1664, BGRA, PR, 0, PR11, 1, 2560, 1664, BGRA, DXGI_DDI_PRIMARY_OPTIONAL, 0,
     DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-small-mode", 1280, 832, BGRA, PR, 0, PR11, 1, 1280, 832, BGRA, 0, 0,
     DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"blt-primary-present-only", 2560, 1664, BGRA, D3D10_DDI_BIND_PRESENT, 0, D3D11_BIND_SHADER_RESOURCE, 1,
     2560, 1664, BGRA, 0, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 0},
    {"primary-size-differs", 2560, 1600, BGRA, PR, 0, PR11, 1, 2560, 1664, BGRA, 0, 0,
     DXGI_DDI_MODE_ROTATION_IDENTITY, 0},
    {"primary-rgba", 2560, 1664, DXGI_FORMAT_R8G8B8A8_UNORM, PR, 0, PR11, 1, 2560, 1664,
     DXGI_FORMAT_R8G8B8A8_UNORM, 0, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 0},
    {"primary-rotated", 2560, 1664, BGRA, PR, 0, PR11, 1, 2560, 1664, BGRA, 0, 0,
     DXGI_DDI_MODE_ROTATION_ROTATE90, 0},
    {"primary-stereo", 2560, 1664, BGRA, PR, 0, PR11, 1, 2560, 1664, BGRA, DXGI_DDI_PRIMARY_STEREO, 0,
     DXGI_DDI_MODE_ROTATION_IDENTITY, 0},
    {"primary-vidpn-uninitialized", 2560, 1664, BGRA, PR, 0, PR11, 1, 2560, 1664, BGRA, 0,
     D3DDDI_ID_UNINITIALIZED, DXGI_DDI_MODE_ROTATION_IDENTITY, 0},
    {"shared-texture", 2560, 1664, BGRA, D3D10_DDI_BIND_SHADER_RESOURCE | D3D10_DDI_BIND_RENDER_TARGET,
     D3D11_RESOURCE_MISC_SHARED, PR11, 0, 0, 0, 0, 0, 0, 0, 0},
    {"present-without-primary-desc", 2560, 1664, BGRA, PR, D3D11_RESOURCE_MISC_SHARED, PR11, 0, 0, 0, 0, 0, 0, 0, 0},
    {"probe-sized-shared", 257, 129, BGRA, D3D10_DDI_BIND_SHADER_RESOURCE, D3D11_RESOURCE_MISC_SHARED,
     D3D11_BIND_SHADER_RESOURCE, 0, 0, 0, 0, 0, 0, 0, 0},
};

static const unsigned forbidden = AGXW_ALLOC_DIRECT_SCANOUT | AGXW_ALLOC_NO_CPU_MAP;

int main(void)
{
    char msg[256];
    unsigned created_flip = 0, refused_flip = 0;

    for (int mode = 1; mode >= 0; mode--) {
        for (size_t i = 0; i < sizeof(shapes) / sizeof(shapes[0]); i++) {
            const struct shape *s = &shapes[i];
            ID3D11Device1 backend = {.refs = 1};
            TRITON_DEVICE dev = {.pDev1 = &backend, .hRTDevice = {(void *)0x11},
                                 .KTCallbacks = {allocate_effect, deallocate_effect}};
            D3D10DDI_MIPINFO mip = {s->width, s->height, 1, s->width, s->height, 1};
            DXGI_DDI_PRIMARY_DESC primary = {
                .Flags = s->pflags, .VidPnSourceId = s->vidpn,
                .ModeDesc = {s->mode_w, s->mode_h, s->mode_fmt, {60, 1},
                             DXGI_DDI_MODE_SCANLINE_ORDER_PROGRESSIVE, s->rotation, 0},
                .DriverFlags = DXGI_DDI_PRIMARY_DRIVER_FLAG_NO_SCANOUT};
            D3D11DDIARG_CREATERESOURCE args = {
                .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
                .Usage = D3D11_USAGE_DEFAULT, .BindFlags = s->bind, .MiscFlags = s->misc11,
                .Format = s->format, .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1,
                .pPrimaryDesc = s->primary ? &primary : NULL};
            TRITON_RESOURCE res = {.Width = s->width, .Height = s->height};
            HRESULT hr;
            unsigned direct = 0;

            memset(&obs, 0, sizeof(obs));
            memset(textures, 0, sizeof(textures));
            bridge_mode = mode;
            bridge_size = round64k((uint64_t)s->width * 4u * s->height);
            hr = tritonCreateAliasedTexture2D(&dev, &args, (D3D10DDI_HRTRESOURCE){(void *)0x22}, &res,
                                              D3D11_USAGE_DEFAULT, 0u, s->bind11, s->misc11);
            for (unsigned k = 0; k < obs.allocate_count; k++)
                direct |= obs.allocate_flags[k] & forbidden;
            direct |= obs.bridge_set & forbidden;
            printf("OBS shape=%s bridge=%d hr=0x%08x allocations=%u flags0=0x%08x bridge_calls=%u bridge_set=0x%08x "
                   "bridge_clear=0x%08x textures=%u texture0_linear_export=%u linear_scanout=%u\n",
                   s->name, mode, (unsigned)hr, obs.allocate_count, obs.allocate_count ? obs.allocate_flags[0] : 0u,
                   obs.bridge_calls, obs.bridge_set, obs.bridge_clear, obs.texture_count,
                   obs.texture_count ? (obs.texture_misc[0] & TRITON_D3D11_MISC_LINEAR_EXPORT) != 0u : 0u,
                   (unsigned)res.IsLinearScanout);
            snprintf(msg, sizeof(msg), "no direct-scanout flags for shape %s bridge=%d", s->name, mode);
            check(direct == 0u && !res.IsLinearScanout, msg);
            {
                /* The linear-tight declaration reaches an allocation only on a primary the bridge took: a flag set
                 * handed to a bridge that declined (bridge=0) is never applied to any allocation. */
                unsigned tight = mode ? obs.bridge_set & CASE_LINEAR_TIGHT : 0u;
                for (unsigned k = 0; k < obs.allocate_count; k++)
                    tight |= obs.allocate_flags[k] & CASE_LINEAR_TIGHT;
                snprintf(msg, sizeof(msg), "linear-tight only on a bridged primary: %s bridge=%d", s->name, mode);
                check(tight == 0u || (s->primary && mode && obs.allocate_count == 0u), msg);
            }
            if (s->flip && mode) {
                /* The bridge is the only reachable path: CreateDevice requires HONEYKRISP_RT_DEVICE=1
                 * (tritonDDI.c:908-911) and with it tritonBridgeBeginResource returns 1 or -1, never 0. */
                unsigned standard = AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE;
                snprintf(msg, sizeof(msg), "flip buffer %s bridge=%d is created", s->name, mode);
                check(hr == S_OK && res.pResource != NULL, msg);
                snprintf(msg, sizeof(msg), "flip buffer %s bridge=%d is a standard PRIMARY|SHAREABLE primary",
                         s->name, mode);
                check(obs.allocate_count == 0u && obs.bridge_calls == 1u &&
                      obs.bridge_set == (standard | CASE_LINEAR_TIGHT) &&
                      (obs.bridge_clear & forbidden) == forbidden && obs.bridge_info == 1u, msg);
                created_flip++;
            } else if (s->flip) {
                /* Non-bridge path (unreachable in this build, kept for coverage): it asks for a standard
                 * primary and then fails closed on a primary that is not tight-linear, as it did before. */
                unsigned standard = AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE;
                snprintf(msg, sizeof(msg), "flip buffer %s bridge=%d asks for a standard primary and is refused",
                         s->name, mode);
                check(hr == DXGI_ERROR_UNSUPPORTED && obs.allocate_count == 1u &&
                      obs.allocate_flags[0] == standard && obs.allocate_primary[0] == 1u, msg);
                refused_flip++;
            }
        }
    }
    snprintf(msg, sizeof(msg), "%u flip-buffer creates through the bridge, %u legacy refusals", created_flip,
             refused_flip);
    check(created_flip == 5u && refused_flip == 5u, msg);
    printf("RESULT PASS checks=%u\n", checks);
    return 0;
}
