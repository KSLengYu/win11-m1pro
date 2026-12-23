/* SPDX-License-Identifier: MIT
 * J813 registered native runtime identity and read-only provider observation.
 * Held files prove stable backing bytes, not a loaded-RAM measurement. */
#include <bcrypt.h>
#include <stdint.h>
#ifndef NATIVE_TRITON_SHA256
#error Native package must bind its exact opt-in UMD build
#endif

struct j813_module {
    const char *name, *sha;
    char path[MAX_PATH * 2];
    HANDLE file;
};
static struct j813_module j813_modules[] = {
    {"dxvk_dxgi.dll", "884b87ef71fbff085e9920565f3a57906f4643f1fc64cfe3929db15221f428aa", {0}, NULL},
    {"dxvk_d3d11.dll", "c36b1639bc88c56ee571d7b2dcdd59728e7ec85d352881967ee3dcf0e724dd0e", {0}, NULL},
    {"vulkan_asahi.dll", "6a039e7fd089f1e9455af1ed92208490c746c430d6b0c879814158d1d881a1de", {0}, NULL},
    {"vulkan-1.dll", "0429254808e7c7800df2571a4aea692bf285329e888c9aca31ae584305e1df43", {0}, NULL},
    {"d3dcompiler_47.dll", NULL, {0}, NULL},
    {"dxvk.conf", "731be0c56181ed215e084b334360fdfba53fda08963f74759153e01e23598039", {0}, NULL},
    {"AuroraD3D11Triton.dll", NATIVE_TRITON_SHA256, {0}, NULL},
    {"dxgi.dll", NULL, {0}, NULL},
    {"d3d11.dll", NULL, {0}, NULL}
};
static const char *j813_output, *j813_compiler_sha, *j813_runtime_dir, *j813_dxgi_sha, *j813_d3d11_sha;
static LUID j813_luid;
static int j813_enabled;
/* Keep the observed ICD mapped through the final audit even if vkDestroyInstance
 * releases the loader's reference. These bounded process-owned pins end at exit. */
static HMODULE j813_module_refs[9];

static int j813_hex(const char *s, unsigned n)
{
    if (!s || strlen(s) != n) return 0;
    for (unsigned i = 0; i < n; i++)
        if (!((s[i] >= '0' && s[i] <= '9') || (s[i] >= 'a' && s[i] <= 'f'))) return 0;
    return 1;
}

static int j813_parse_luid(const char *s)
{
    char hi[9], lo[9];
    if (!s || strlen(s) != 17 || s[8] != ':') return 0;
    memcpy(hi, s, 8); hi[8] = 0; memcpy(lo, s + 9, 8); lo[8] = 0;
    if (!j813_hex(hi, 8) || !j813_hex(lo, 8)) return 0;
    j813_luid.HighPart = (LONG)strtoul(hi, NULL, 16);
    j813_luid.LowPart = strtoul(lo, NULL, 16);
    j813_enabled = j813_luid.HighPart != 0 || j813_luid.LowPart != 0;
    return j813_enabled;
}

static int j813_same_luid(LUID v)
{
    return v.HighPart == j813_luid.HighPart && v.LowPart == j813_luid.LowPart;
}

static int j813_hash_handle(HANDLE file, char out[65])
{
    BCRYPT_ALG_HANDLE alg = NULL;
    BCRYPT_HASH_HANDLE hash = NULL;
    unsigned char bytes[65536], digest[32];
    DWORD n; LARGE_INTEGER start; int ok = 0;
    start.QuadPart = 0;
    if (!SetFilePointerEx(file, start, NULL, FILE_BEGIN) ||
        BCryptOpenAlgorithmProvider(&alg, BCRYPT_SHA256_ALGORITHM, NULL, 0) < 0 ||
        BCryptCreateHash(alg, &hash, NULL, 0, NULL, 0, 0) < 0) goto done;
    for (;;) {
        if (!ReadFile(file, bytes, sizeof bytes, &n, NULL)) goto done;
        if (!n) break;
        if (BCryptHashData(hash, bytes, n, 0) < 0) goto done;
    }
    if (BCryptFinishHash(hash, digest, sizeof digest, 0) < 0) goto done;
    for (unsigned i = 0; i < 32; i++) sprintf(out + 2*i, "%02x", digest[i]);
    out[64] = 0; ok = 1;
done:
    if (hash) BCryptDestroyHash(hash);
    if (alg) BCryptCloseAlgorithmProvider(alg, 0);
    return ok;
}

static int j813_absolute(const char *p)
{
    char full[MAX_PATH * 2];
    DWORD n;
    if (!p || strlen(p) < 3 || p[1] != ':' || p[2] != '\\' || strchr(p, '/')) return 0;
    n = GetFullPathNameA(p, sizeof full, full, NULL);
    return n && n < sizeof full && !_stricmp(full, p);
}

static int j813_no_foreign_environment(void)
{
    LPCH environment = GetEnvironmentStringsA();
    if (!environment) return 0;
    int ok = 1;
    for (const char *p = environment; *p; p += strlen(p) + 1) {
        if (!_strnicmp(p, "VK_", 3) || !_strnicmp(p, "DXVK_", 5) ||
            !_strnicmp(p, "HONEYKRISP_", 11) || !_strnicmp(p, "MESA_", 5) ||
            !_strnicmp(p, "AGX_", 4) || !_strnicmp(p, "ENABLE_VULKAN_", 14) ||
            !_strnicmp(p, "TRITON_", 7) || !_strnicmp(p, "AURORA_", 7)) {
            printf("FAIL J813 foreign graphics environment\n"); ok = 0; break;
        }
    }
    FreeEnvironmentStringsA(environment);
    if (!ok) return 0;
    return 1;
}

/* The UMD reads the Win32 environment; Honeykrisp reads shared-UCRT getenv.
 * CRT startup precedes main, so Win32-only changes leave its copy stale. */
static int
j813_set_owned_environment(const char *name, const char *value)
{
    char actual[MAX_PATH * 2];
    size_t length = strlen(value);
    if (length >= sizeof actual || !SetEnvironmentVariableA(name, value) ||
        _putenv_s(name, value) != 0) return 0;
    const char *crt = getenv(name);
    DWORD n = GetEnvironmentVariableA(name, actual, (DWORD)sizeof actual);
    return n == length && n < sizeof actual && !strcmp(actual, value) &&
           crt && !strcmp(crt, value);
}

static int j813_hold_modules(const char *directory)
{
    char system[MAX_PATH * 2], hash[65];
    UINT n = GetSystemDirectoryA(system, sizeof system);
    if (!j813_absolute(directory) || !j813_absolute(j813_output) || !n || n >= sizeof system ||
        !j813_hex(j813_compiler_sha, 64) || strcmp(j813_compiler_sha, "a32fc7f9b88c8774db9d0032885397fa879f2328f3fd12ec901ef40831d03b96") || !j813_no_foreign_environment()) return 0;
    if (GetModuleHandleA("winevulkan.dll") || GetModuleHandleA("vulkan-1.dll") ||
        GetModuleHandleA("vulkan_asahi.dll") || GetModuleHandleA("AuroraD3D11Triton.dll") ||
        GetModuleHandleA("dxvk_dxgi.dll") || GetModuleHandleA("dxvk_d3d11.dll") ||
        GetModuleHandleA("d3dcompiler_47.dll") ||
        GetModuleHandleA("d3d11.dll") || GetModuleHandleA("dxgi.dll")) return 0;
    j813_modules[4].sha = j813_compiler_sha;
    j813_modules[7].sha = j813_dxgi_sha; j813_modules[8].sha = j813_d3d11_sha;
    for (unsigned i = 0; i < sizeof j813_modules / sizeof j813_modules[0]; i++) {
        struct j813_module *m = &j813_modules[i];
        const char *dir = (i < 3 || i == 5 || i == 6) ? directory : system;
        if (snprintf(m->path, sizeof m->path, "%s\\%s", dir, m->name) >= (int)sizeof m->path) return 0;
        m->file = CreateFileA(m->path, GENERIC_READ, FILE_SHARE_READ, NULL, OPEN_EXISTING,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_OPEN_REPARSE_POINT, NULL);
        BY_HANDLE_FILE_INFORMATION info;
        if (m->file == INVALID_HANDLE_VALUE || !GetFileInformationByHandle(m->file, &info) ||
            (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY | FILE_ATTRIBUTE_REPARSE_POINT)) ||
            !j813_hash_handle(m->file, hash) || strcmp(hash, m->sha)) return 0;
        printf("J813_FILE name=%s sha256=%s bytes=%llu path=%s\n", m->name, hash,
               ((unsigned long long)info.nFileSizeHigh << 32) | info.nFileSizeLow, m->path);
    }
    if (!CreateDirectoryA(j813_output, NULL)) return 0;
    if (!j813_set_owned_environment("HONEYKRISP_RT_DEVICE", "1") ||
        !j813_set_owned_environment("DXVK_CONFIG_FILE", j813_modules[5].path) ||
        !j813_set_owned_environment("DXVK_SHADER_CACHE", "0") ||
        !j813_set_owned_environment("DXVK_NO_VR", "1") ||
        !j813_set_owned_environment("DXVK_LOG_PATH", j813_output)) return 0;
    printf("J813_CONFIG defaults=1 shader_cache=0 no_vr=1 runtime_bridge=1 log_path=%s\n", j813_output);
    return 1;
}

static int j813_modules_loaded(int report)
{
    char path[MAX_PATH * 2], hash[65];
    for (unsigned i = 0; i < sizeof j813_modules / sizeof j813_modules[0]; i++) {
        struct j813_module *m = &j813_modules[i];
        if (i == 5) {
            if (!j813_hash_handle(m->file, hash) || strcmp(hash, m->sha)) return 0;
            continue;
        }
        if (!report && (i < 3 || i == 6)) continue;
        if (!j813_module_refs[i] && !GetModuleHandleExA(0, m->name, &j813_module_refs[i])) return 0;
        HMODULE module = j813_module_refs[i];
        DWORD n = module ? GetModuleFileNameA(module, path, sizeof path) : 0;
        if (!n || n >= sizeof path || _stricmp(path, m->path) ||
            !j813_hash_handle(m->file, hash) || strcmp(hash, m->sha)) return 0;
        if (report) printf("J813_MODULE name=%s sha256=%s path=%s\n", m->name, hash, path);
    }
    return !GetModuleHandleA("winevulkan.dll");
}

static int j813_dump(const char *leaf, const void *bytes, DWORD length)
{
    char path[MAX_PATH * 2], hash[65];
    DWORD written = 0;
    if (snprintf(path, sizeof path, "%s\\%s", j813_output, leaf) >= (int)sizeof path) return 0;
    HANDLE f = CreateFileA(path, GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ, NULL, CREATE_NEW,
                           FILE_ATTRIBUTE_NORMAL, NULL);
    if (f == INVALID_HANDLE_VALUE) return 0;
    int ok = WriteFile(f, bytes, length, &written, NULL) && written == length &&
             FlushFileBuffers(f) && j813_hash_handle(f, hash);
    if (!CloseHandle(f)) ok = 0;
    if (ok) printf("J813_ARTIFACT name=%s bytes=%lu sha256=%s\n", leaf, (unsigned long)length, hash);
    return ok;
}

static int j813_close_files(void)
{
    int ok = 1;
    for (unsigned i = 0; i < sizeof j813_modules / sizeof j813_modules[0]; i++)
        if (j813_modules[i].file && j813_modules[i].file != INVALID_HANDLE_VALUE) {
            if (!CloseHandle(j813_modules[i].file)) ok = 0;
            j813_modules[i].file = NULL;
        }
    return ok;
}

#include "native_runtime.h"
