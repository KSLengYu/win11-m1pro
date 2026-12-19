/* SPDX-License-Identifier: MIT */
/* Standard primaries are linear at the contract's pitch (R25). EXPECTED RED until the coordinator's word on the
 * design note (ruling of 2026-11-17 23:20): the user-mode half of the fix is not written yet.
 *
 * Drives the real tritonCreateAliasedTexture2D through the runtime-device bridge (the only reachable path)
 * for every primary shape, with three backend behaviours:
 *   exact      the backend gives a linear image whose rows are the contract's pitch;
 *   padded     the backend gives a linear image whose rows are 64 bytes longer;
 *   no-linear  the backend gives no linear image at all.
 * Required for every standard primary the user-mode driver creates (hr == S_OK):
 *   it asked the backend for a linear image (TRITON_D3D11_MISC_LINEAR_EXPORT), the image it accepted has
 *   offset 0 and rows of exactly width x 4 bytes (the contract's pitch for a standard primary; ruling PM16,
 *   2026-11-17: PITCH_ALIGN128 is never set where it would change the pitch, e.g. 12160 against 12096 at
 *   width 3024), and the allocation it hands the kernel is 64 KiB-rounded pitch x height
 *   (km/AppleAgxWddmMemory.c:15136-15149), in a kernel standard format.
 *   Declaration (existing contract fields, agxw_contract.h:3326-3333): the flag set handed to the bridge is
 *   exactly PRIMARY|SHAREABLE with PITCH_ALIGN128 in the clear set, so agxw_alloc_pitch(width, flags) is
 *   width x 4, and the reserved word is the standard descriptor agxw_standard_desc_pack(width, height, format)
 *   that the contract defines for linear standard surfaces (agxw_contract.h:3335-3342).
 * Required for every primary it cannot make so (padded, no-linear, non-standard format): fail closed, i.e. an
 * error result, no resource, and the runtime allocation retired. With the exact backend, every BGRA/BGRX
 * primary must be created, so failing closed everywhere cannot pass. */
struct lshape {
    const char *name;
    UINT width, height;
    DXGI_FORMAT format;
    UINT bind, bind11;
    UINT mode_w, mode_h;
    DXGI_FORMAT mode_fmt;
    UINT pflags, rotation;
    int standard_format;
};
#define LBGRA DXGI_FORMAT_B8G8R8A8_UNORM
#define LPR (D3D10_DDI_BIND_PRESENT | D3D10_DDI_BIND_RENDER_TARGET)
#define LPR11 (D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE)
static const struct lshape lshapes[] = {
    {"flip-buffer", 2560, 1664, LBGRA, LPR, LPR11, 2560, 1664, LBGRA, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-srgb", 2560, 1664, DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, LPR, LPR11, 2560, 1664,
     DXGI_FORMAT_B8G8R8A8_UNORM_SRGB, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-bgrx", 2560, 1664, DXGI_FORMAT_B8G8R8X8_UNORM, LPR, LPR11, 2560, 1664,
     DXGI_FORMAT_B8G8R8X8_UNORM, 0, DXGI_DDI_MODE_ROTATION_UNSPECIFIED, 1},
    {"flip-buffer-small-mode", 1280, 832, LBGRA, LPR, LPR11, 1280, 832, LBGRA, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-odd-width", 1366, 768, LBGRA, LPR, LPR11, 1366, 768, LBGRA, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"flip-buffer-3024", 3024, 1964, LBGRA, LPR, LPR11, 3024, 1964, LBGRA, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"blt-primary-present-only", 2560, 1664, LBGRA, D3D10_DDI_BIND_PRESENT, D3D11_BIND_SHADER_RESOURCE, 2560, 1664,
     LBGRA, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"primary-size-differs", 2560, 1600, LBGRA, LPR, LPR11, 2560, 1664, LBGRA, 0, DXGI_DDI_MODE_ROTATION_IDENTITY, 1},
    {"primary-rotated", 2560, 1664, LBGRA, LPR, LPR11, 2560, 1664, LBGRA, 0, DXGI_DDI_MODE_ROTATION_ROTATE90, 1},
    {"primary-rgba", 2560, 1664, DXGI_FORMAT_R8G8B8A8_UNORM, LPR, LPR11, 2560, 1664, DXGI_FORMAT_R8G8B8A8_UNORM, 0,
     DXGI_DDI_MODE_ROTATION_IDENTITY, 0},
};
static const char *const backends[] = {"exact", "padded", "no-linear"};

int main(void)
{
    unsigned violations = 0, cases = 0, created = 0, closed = 0;
    uint64_t probe_desc = 0;

    /* R26: the kernel's standard-primary test as ruled for S4 (modeled in create-model.h). */
    assert(agxw_standard_desc_pack(2560, 1664, D3DDDIFMT_A8R8G8B8, &probe_desc) == 0);
    if (kernel_standard_primary_admits(AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE, probe_desc, 17039360u) ||
        !kernel_standard_primary_admits(AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE | CASE_LINEAR_TIGHT, probe_desc,
                                        17039360u) ||
        kernel_standard_primary_admits(AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE | CASE_LINEAR_TIGHT |
                                       AGXW_ALLOC_PITCH_ALIGN128, probe_desc, 17039360u)) {
        printf("VIOLATION kernel model: a primary without LINEAR_TIGHT, or with PITCH_ALIGN128, is admitted, or one with"
               " it is refused (the contract must list the bit in AGXW_ALLOC_FLAGS_ALL)\n");
        violations++;
    } else {
        printf("PASS kernel model refuses PRIMARY|SHAREABLE without LINEAR_TIGHT and admits it with the bit\n");
    }

    for (size_t i = 0; i < sizeof(lshapes) / sizeof(lshapes[0]); i++) {
        for (int b = 0; b < 3; b++) {
            const struct lshape *s = &lshapes[i];
            ID3D11Device1 backend = {.refs = 1};
            TRITON_DEVICE dev = {.pDev1 = &backend, .hRTDevice = {(void *)0x11},
                                 .KTCallbacks = {allocate_effect, deallocate_effect}};
            D3D10DDI_MIPINFO mip = {s->width, s->height, 1, s->width, s->height, 1};
            DXGI_DDI_PRIMARY_DESC primary = {
                .VidPnSourceId = 0, .Flags = s->pflags,
                .ModeDesc = {s->mode_w, s->mode_h, s->mode_fmt, {60, 1},
                             DXGI_DDI_MODE_SCANLINE_ORDER_PROGRESSIVE, s->rotation, 0}};
            D3D11DDIARG_CREATERESOURCE args = {
                .pMipInfoList = &mip, .ResourceDimension = D3D10DDIRESOURCE_TEXTURE2D,
                .Usage = D3D11_USAGE_DEFAULT, .BindFlags = s->bind, .Format = s->format,
                .SampleDesc = {1, 0}, .MipLevels = 1, .ArraySize = 1, .pPrimaryDesc = &primary};
            TRITON_RESOURCE res = {.Width = s->width, .Height = s->height};
            const uint32_t flags = AGXW_ALLOC_PRIMARY | AGXW_ALLOC_SHAREABLE;
            const uint64_t pitch = (uint64_t)s->width * 4u;
            const uint64_t want_size = round64k(pitch * s->height);
            const char *why = NULL;
            HRESULT hr;

            memset(&obs, 0, sizeof(obs));
            memset(textures, 0, sizeof(textures));
            runtime_deallocations = 0;
            bridge_mode = 1;
            backend_linear = b != 2;
            backend_pitch_pad = b == 1 ? 64u : 0u;
            /* The backend's allocation follows its own image: rows as it lays them out. */
            bridge_size = round64k((uint64_t)(s->width * 4u + backend_pitch_pad) * s->height);
            hr = tritonCreateAliasedTexture2D(&dev, &args, (D3D10DDI_HRTRESOURCE){(void *)0x22}, &res,
                                              D3D11_USAGE_DEFAULT, 0u, s->bind11, 0u);
            cases++;
            if (SUCCEEDED(hr)) {
                const ID3D11Texture2D *t = (const ID3D11Texture2D *)res.pResource;
                created++;
                if (!s->standard_format)
                    why = "created a primary in a format the kernel's standard primary refuses";
                else if (t == NULL || !t->linear)
                    why = "created a standard primary without asking the backend for a linear image";
                else if (b != 0)
                    why = "accepted a backend image whose rows are not the contract's pitch";
                else if (bridge_size != want_size)
                    why = "handed the kernel an allocation that is not 64K-rounded pitch x height";
                else if (obs.bridge_set != (flags | CASE_LINEAR_TIGHT) ||
                         (obs.bridge_clear & AGXW_ALLOC_PITCH_ALIGN128) == 0u ||
                         agxw_alloc_pitch(s->width, obs.bridge_set) != pitch)
                    why = "declared flags whose contract pitch is not width x 4 (PITCH_ALIGN128 not cleared)";
                else {
                    uint64_t desc = 0;
                    uint32_t fmt = s->format == DXGI_FORMAT_B8G8R8X8_UNORM ||
                                   s->format == DXGI_FORMAT_B8G8R8X8_UNORM_SRGB ? D3DDDIFMT_X8R8G8B8
                                                                                : D3DDDIFMT_A8R8G8B8;
                    if (agxw_standard_desc_pack(s->width, s->height, fmt, &desc) != 0 ||
                        obs.bridge_reserved != desc)
                        why = "declared no standard descriptor (width, height, format) for the linear surface";
                }
            } else {
                closed++;
                if (s->standard_format && b == 0)
                    why = "refused a primary the exact backend can make linear at the contract's pitch";
                else if (res.pResource != NULL)
                    why = "failed but kept a resource";
                else if (obs.bridge_calls != 0u && runtime_deallocations == 0u)
                    why = "failed without retiring the runtime allocation";
            }
            printf("%s shape=%s backend=%s hr=0x%08x pitch_want=%llu size_want=%llu backend_size=%llu"
                   " linear_export=%u%s%s\n", why ? "VIOLATION" : "PASS", s->name, backends[b], (unsigned)hr,
                   (unsigned long long)pitch, (unsigned long long)want_size, (unsigned long long)bridge_size,
                   obs.texture_count ? (obs.texture_misc[0] & TRITON_D3D11_MISC_LINEAR_EXPORT) != 0u : 0u,
                   why ? ": " : "", why ? why : "");
            violations += why != NULL;
        }
    }
    printf("SUMMARY cases=%u created=%u failed_closed=%u violations=%u\n", cases, created, closed, violations);
    if (violations) {
        printf("RESULT RED standard primaries are not yet linear at the contract's pitch\n");
        return 4;
    }
    printf("RESULT PASS checks=%u\n", cases);
    return 0;
}
