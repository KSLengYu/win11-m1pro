/* SPDX-License-Identifier: MIT */
/*
 * aurora-bless.exe - Phase 3B Apple NVRAM & APFS boot switcher CLI.
 *
 * Zero-CRT standalone ARM64 executable (statically imports kernel32.dll only;
 * dynamically loads setupapi.dll / newdev.dll for --install-root and
 * advapi32.dll for reboot-macos).
 *
 * Usage:
 *   aurora-bless.exe --install-root <inf_path>
 *   aurora-bless.exe info
 *   aurora-bless.exe status | list
 *   aurora-bless.exe set-next-macos
 *   aurora-bless.exe set-next <index>
 *   aurora-bless.exe clear-next
 *   aurora-bless.exe set-default-macos
 *   aurora-bless.exe set-default <index>
 *   aurora-bless.exe reboot-macos [--persistent]
 */

#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <winioctl.h>
#include <stdint.h>
#include <stddef.h>

#include "../AppleNvramIoctl.h"
#include "../AppleNvramFormat.h"
#include "../AppleNvramApfs.h"

/* -------------------------------------------------------------------------- */
/* Zero-CRT helpers                                                           */
/* -------------------------------------------------------------------------- */

static void z_zero(void *p, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)p;
    for (size_t i = 0; i < n; ++i)
        b[i] = 0u;
}

void * __cdecl memcpy(void *dst, const void *src, size_t n)
{
    volatile uint8_t *d = (volatile uint8_t *)dst;
    const volatile uint8_t *s = (const volatile uint8_t *)src;
    for (size_t i = 0; i < n; ++i)
        d[i] = s[i];
    return dst;
}

void * __cdecl memset(void *dst, int val, size_t n)
{
    volatile uint8_t *b = (volatile uint8_t *)dst;
    for (size_t i = 0; i < n; ++i)
        b[i] = (uint8_t)val;
    return dst;
}

static size_t z_strlen(const char *s)
{
    size_t n = 0u;
    while (s && s[n] != '\0')
        n++;
    return n;
}

static int z_streq_n(const char *a, uint32_t aLen, const char *b)
{
    size_t bLen = z_strlen(b);
    if ((size_t)aLen != bLen)
        return 0;
    for (size_t i = 0; i < bLen; ++i) {
        if (a[i] != b[i])
            return 0;
    }
    return 1;
}

static int z_starts_with(const char *s, const char *prefix)
{
    size_t i = 0u;
    if (!s || !prefix)
        return 0;
    while (prefix[i] != '\0') {
        if (s[i] != prefix[i])
            return 0;
        i++;
    }
    return 1;
}

static int z_parse_u32(const WCHAR *s, uint32_t *out)
{
    uint32_t val = 0u;
    if (!s || *s == L'\0' || !out)
        return 0;
    while (*s != L'\0') {
        if (*s < L'0' || *s > L'9')
            return 0;
        uint32_t d = (uint32_t)(*s - L'0');
        if (val > (0xffffffffu - d) / 10u)
            return 0;
        val = val * 10u + d;
        s++;
    }
    *out = val;
    return 1;
}

static int z_wstreq(const WCHAR *a, const WCHAR *b)
{
    size_t i = 0u;
    if (!a || !b)
        return 0;
    while (a[i] != L'\0' && b[i] != L'\0') {
        if (a[i] != b[i])
            return 0;
        i++;
    }
    return a[i] == b[i];
}

static void write_all(HANDLE h, const void *data, size_t len)
{
    const uint8_t *p = (const uint8_t *)data;
    size_t off = 0u;
    while (off < len) {
        DWORD chunk = (len - off > 65536u) ? 65536u : (DWORD)(len - off);
        DWORD written = 0u;
        if (!WriteFile(h, p + off, chunk, &written, NULL) || written == 0u)
            break;
        off += written;
    }
}

static void out_str(const char *s)
{
    write_all(GetStdHandle(STD_OUTPUT_HANDLE), s, z_strlen(s));
}

static void out_bytes_ascii(const uint8_t *p, uint32_t len)
{
    char buf[256];
    uint32_t n = 0u;
    for (uint32_t i = 0u; i < len && n + 4u < sizeof(buf); ++i) {
        uint8_t c = p[i];
        if (c >= 0x20u && c <= 0x7eu) {
            buf[n++] = (char)c;
        } else {
            static const char kHex[] = "0123456789ABCDEF";
            buf[n++] = '%';
            buf[n++] = kHex[(c >> 4) & 0xfu];
            buf[n++] = kHex[c & 0xfu];
        }
    }
    write_all(GetStdHandle(STD_OUTPUT_HANDLE), buf, n);
}

static void out_u64(uint64_t v)
{
    char tmp[32];
    char rev[32];
    int n = 0;
    do {
        tmp[n++] = (char)('0' + (v % 10ULL));
        v /= 10ULL;
    } while (v != 0ULL);
    for (int i = 0; i < n; ++i)
        rev[i] = tmp[n - 1 - i];
    rev[n] = '\0';
    out_str(rev);
}

static void out_hex_u64(uint64_t v, int width)
{
    static const char kHex[] = "0123456789abcdef";
    char buf[20];
    char rev[20];
    int n = 0;
    do {
        buf[n++] = kHex[v & 0xfULL];
        v >>= 4;
    } while (v != 0ULL || n < width);
    rev[0] = '0';
    rev[1] = 'x';
    for (int i = 0; i < n; ++i)
        rev[2 + i] = buf[n - 1 - i];
    rev[2 + n] = '\0';
    out_str(rev);
}

static void out_hex_byte(uint8_t v)
{
    static const char kHex[] = "0123456789abcdef";
    char buf[3];
    buf[0] = kHex[(v >> 4) & 0xfu];
    buf[1] = kHex[v & 0xfu];
    buf[2] = '\0';
    out_str(buf);
}

/* -------------------------------------------------------------------------- */
/* --install-root (dynamically loads setupapi.dll + newdev.dll)               */
/* -------------------------------------------------------------------------- */

typedef struct _SP_DEVINFO_DATA_LOCAL {
    DWORD cbSize;
    GUID  ClassGuid;
    DWORD DevInst;
    ULONG_PTR Reserved;
} SP_DEVINFO_DATA_LOCAL;

typedef HANDLE (WINAPI *PFN_SetupDiCreateDeviceInfoList)(const GUID *, HWND);
typedef BOOL   (WINAPI *PFN_SetupDiCreateDeviceInfoW)(HANDLE, LPCWSTR, const GUID *, LPCWSTR, HWND, DWORD, SP_DEVINFO_DATA_LOCAL *);
typedef BOOL   (WINAPI *PFN_SetupDiSetDeviceRegistryPropertyW)(HANDLE, SP_DEVINFO_DATA_LOCAL *, DWORD, const BYTE *, DWORD);
typedef BOOL   (WINAPI *PFN_SetupDiCallClassInstaller)(UINT, HANDLE, SP_DEVINFO_DATA_LOCAL *);
typedef BOOL   (WINAPI *PFN_SetupDiDestroyDeviceInfoList)(HANDLE);
typedef BOOL   (WINAPI *PFN_UpdateDriverForPlugAndPlayDevicesW)(HWND, LPCWSTR, LPCWSTR, DWORD, PBOOL);

static const GUID kClassSystem = {
    0x4d36e97du, 0xe325u, 0x11ceu, { 0xbfu, 0xc1u, 0x08u, 0x00u, 0x2bu, 0xe1u, 0x03u, 0x18u }
};

static int cmd_install_root(const WCHAR *infPath)
{
    static const WCHAR hwId[] = L"ROOT\\AURORA_NVRAM\0";
    HMODULE hNewdev = LoadLibraryW(L"newdev.dll");
    HMODULE hSetup = LoadLibraryW(L"setupapi.dll");
    BOOL reboot = FALSE;

    if (!hNewdev || !hSetup) {
        out_str("ERR: failed to load newdev.dll/setupapi.dll\r\n");
        return 1;
    }

    PFN_UpdateDriverForPlugAndPlayDevicesW pUpdate =
        (PFN_UpdateDriverForPlugAndPlayDevicesW)GetProcAddress(hNewdev, "UpdateDriverForPlugAndPlayDevicesW");
    PFN_SetupDiCreateDeviceInfoList pCreateList =
        (PFN_SetupDiCreateDeviceInfoList)GetProcAddress(hSetup, "SetupDiCreateDeviceInfoList");
    PFN_SetupDiCreateDeviceInfoW pCreateInfo =
        (PFN_SetupDiCreateDeviceInfoW)GetProcAddress(hSetup, "SetupDiCreateDeviceInfoW");
    PFN_SetupDiSetDeviceRegistryPropertyW pSetProp =
        (PFN_SetupDiSetDeviceRegistryPropertyW)GetProcAddress(hSetup, "SetupDiSetDeviceRegistryPropertyW");
    PFN_SetupDiCallClassInstaller pCallInst =
        (PFN_SetupDiCallClassInstaller)GetProcAddress(hSetup, "SetupDiCallClassInstaller");
    PFN_SetupDiDestroyDeviceInfoList pDestroy =
        (PFN_SetupDiDestroyDeviceInfoList)GetProcAddress(hSetup, "SetupDiDestroyDeviceInfoList");

    if (!pUpdate || !pCreateList || !pCreateInfo || !pSetProp || !pCallInst || !pDestroy) {
        out_str("ERR: missing SetupAPI/newdev exports\r\n");
        return 2;
    }

    /* Update existing device if already present (INSTALLFLAG_FORCE = 1). */
    if (pUpdate(NULL, hwId, infPath, 1u, &reboot)) {
        out_str("INSTALL_ROOT_OK: updated existing ROOT\\AURORA_NVRAM (reboot=");
        out_u64((uint64_t)reboot);
        out_str(")\r\n");
        return 0;
    }

    HANDLE hDevInfo = pCreateList(&kClassSystem, NULL);
    if (hDevInfo == INVALID_HANDLE_VALUE) {
        out_str("ERR: SetupDiCreateDeviceInfoList err=");
        out_u64(GetLastError());
        out_str("\r\n");
        return 3;
    }

    SP_DEVINFO_DATA_LOCAL devData;
    z_zero(&devData, sizeof(devData));
    devData.cbSize = sizeof(devData);

    /* DICD_GENERATE_ID = 1 */
    if (!pCreateInfo(hDevInfo, L"System", &kClassSystem,
                     L"Aurora Apple SPI NOR NVRAM Controller", NULL, 1u, &devData)) {
        out_str("ERR: SetupDiCreateDeviceInfoW err=");
        out_u64(GetLastError());
        out_str("\r\n");
        pDestroy(hDevInfo);
        return 4;
    }

    /* SPDRP_HARDWAREID = 1 */
    if (!pSetProp(hDevInfo, &devData, 1u, (const BYTE *)hwId, (DWORD)sizeof(hwId))) {
        out_str("ERR: SetupDiSetDeviceRegistryPropertyW err=");
        out_u64(GetLastError());
        out_str("\r\n");
        pDestroy(hDevInfo);
        return 5;
    }

    /* DIF_REGISTERDEVICE = 0x19 */
    if (!pCallInst(0x19u, hDevInfo, &devData)) {
        out_str("ERR: DIF_REGISTERDEVICE err=");
        out_u64(GetLastError());
        out_str("\r\n");
        pDestroy(hDevInfo);
        return 6;
    }

    pDestroy(hDevInfo);

    if (!pUpdate(NULL, hwId, infPath, 1u, &reboot)) {
        out_str("ERR: UpdateDriverForPlugAndPlayDevicesW err=");
        out_u64(GetLastError());
        out_str("\r\n");
        return 7;
    }

    out_str("INSTALL_ROOT_OK: created and bound ROOT\\AURORA_NVRAM (reboot=");
    out_u64((uint64_t)reboot);
    out_str(")\r\n");
    return 0;
}

/* -------------------------------------------------------------------------- */
/* Driver access & NVRAM reading                                              */
/* -------------------------------------------------------------------------- */

static int open_nvram_and_info(HANDLE *hOut, APPLE_NVRAM_INFO *info, int writeAccess)
{
    DWORD access = writeAccess ? (GENERIC_READ | GENERIC_WRITE) : GENERIC_READ;
    HANDLE h = CreateFileW(APPLE_NVRAM_WIN32_PATH, access, 0u, NULL,
                           OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        out_str("ERR: CreateFileW(\\\\.\\AppleNvram) err=");
        out_u64(GetLastError());
        out_str("\r\n");
        return 0;
    }

    z_zero(info, sizeof(*info));
    DWORD ret = 0u;
    if (!DeviceIoControl(h, IOCTL_APPLE_NVRAM_GET_INFO, NULL, 0u,
                         info, sizeof(*info), &ret, NULL) ||
        ret < sizeof(*info)) {
        out_str("ERR: IOCTL_APPLE_NVRAM_GET_INFO err=");
        out_u64(GetLastError());
        out_str("\r\n");
        CloseHandle(h);
        return 0;
    }

    *hOut = h;
    return 1;
}

static void print_info(const APPLE_NVRAM_INFO *info)
{
    out_str("Ready="); out_u64(info->Ready);
    out_str(" ReadOnly="); out_u64(info->ReadOnly);
    out_str(" Version="); out_u64(info->Version);
    out_str(" FailStep="); out_u64(info->FailStep);
    out_str(" NtStatus="); out_hex_u64(info->NtStatus, 8);
    out_str("\r\n");

    out_str("ChipId="); out_hex_u64(info->ChipId, 4);
    out_str(" SpiPa="); out_hex_u64(info->SpiPa, 9);
    out_str(" SpiSize="); out_hex_u64(info->SpiSize, 0);
    out_str("\r\n");

    out_str("NvramOffset="); out_hex_u64(info->NvramOffset, 6);
    out_str(" NvramSize="); out_hex_u64(info->NvramSize, 0);
    out_str(" AnvramBankSize="); out_hex_u64(info->AnvramBankSize, 0);
    out_str(" AnvramBankCount="); out_u64(info->AnvramBankCount);
    out_str("\r\n");

    out_str("PmgrCount="); out_u64(info->PmgrCount);
    for (uint32_t i = 0u; i < info->PmgrCount && i < APPLE_NVRAM_MAX_PMGR_SLOTS; ++i) {
        out_str(" ["); out_u64(i); out_str("]=");
        out_hex_u64(info->PmgrStatesBefore[i], 8);
        out_str("->");
        out_hex_u64(info->PmgrStatesAfter[i], 8);
    }
    out_str("\r\n");

    out_str("ShiftCfgBefore="); out_hex_u64(info->ShiftCfgBefore, 8);
    out_str(" ShiftCfgAfter="); out_hex_u64(info->ShiftCfgAfter, 8);
    out_str(" ClkDiv="); out_u64(info->ClkDiv);
    out_str(" StatusReg1="); out_hex_u64(info->StatusReg1, 2);
    out_str("\r\n");

    out_str("PreInit: Cfg="); out_hex_u64(info->CfgBefore, 8);
    out_str(" Pin="); out_hex_u64(info->PinBefore, 8);
    out_str(" PinCfg="); out_hex_u64(info->PinCfgBefore, 8);
    out_str(" ClkDiv="); out_hex_u64(info->ClkDivBefore, 8);
    out_str(" SckCfg="); out_hex_u64(info->SckCfgBefore, 8);
    out_str(" SckPhases="); out_hex_u64(info->SckPhasesBefore, 8);
    out_str(" UnkPhase="); out_hex_u64(info->UnkPhaseBefore, 8);
    out_str("\r\n");

    out_str("Gpio0Pa="); out_hex_u64(info->Gpio0Pa, 9);
    out_str(" Spi1PinRegs[10,11,32,33]=");
    for (uint32_t i = 0u; i < 4u; ++i) {
        out_hex_u64(info->Spi1PinRegs[i], 8);
        if (i != 3u) out_str(",");
    }
    out_str("\r\n");

    out_str("WokeFromDpd="); out_u64(info->WokeFromDpd);
    out_str(" RawRdIdPre=");
    for (uint32_t i = 0u; i < 4u; ++i) { out_hex_byte(info->RawRdIdPreWake[i]); if (i != 3u) out_str(" "); }
    out_str(" RawRdIdPost=");
    for (uint32_t i = 0u; i < 4u; ++i) { out_hex_byte(info->RawRdIdPostWake[i]); if (i != 3u) out_str(" "); }
    out_str("\r\n");

    out_str("JedecId=");
    out_hex_byte(info->JedecId[0]); out_str(" ");
    out_hex_byte(info->JedecId[1]); out_str(" ");
    out_hex_byte(info->JedecId[2]);
    out_str(" FlashCapacityBytes="); out_u64(info->FlashCapacityBytes);
    out_str(" ("); out_u64(info->FlashCapacityBytes / (1024u * 1024u)); out_str(" MiB)\r\n");
}

static int read_full_nvram(HANDLE h, uint32_t size, uint8_t *buf)
{
    uint32_t off = 0u;
    while (off < size) {
        APPLE_NVRAM_READ_REQ req;
        DWORD chunk = size - off;
        DWORD ret = 0u;
        if (chunk > APPLE_NVRAM_MAX_READ_CHUNK)
            chunk = APPLE_NVRAM_MAX_READ_CHUNK;
        req.Offset = off;
        req.Length = chunk;
        if (!DeviceIoControl(h, IOCTL_APPLE_NVRAM_READ, &req, sizeof(req),
                             buf + off, chunk, &ret, NULL) ||
            ret != chunk) {
            out_str("ERR: IOCTL_APPLE_NVRAM_READ off=");
            out_hex_u64(off, 0);
            out_str(" err=");
            out_u64(GetLastError());
            out_str("\r\n");
            return 0;
        }
        off += chunk;
    }
    return 1;
}

typedef struct _ENUM_PRINT_CTX {
    uint32_t SystemCount;
    uint32_t CommonCount;
} ENUM_PRINT_CTX;

static int enum_print_cb(
    int IsSystem,
    const uint8_t *Key,
    uint32_t KeyLen,
    const uint8_t *Val,
    uint32_t ValLen,
    void *UserCtx
    )
{
    ENUM_PRINT_CTX *c = (ENUM_PRINT_CTX *)UserCtx;
    if (IsSystem) {
        c->SystemCount++;
        out_str("  system:");
        out_bytes_ascii(Key, KeyLen);
        if (z_streq_n((const char *)Key, KeyLen, "boot-volume") ||
            z_streq_n((const char *)Key, KeyLen, "alt-boot-volume") ||
            z_streq_n((const char *)Key, KeyLen, "auto-boot")) {
            out_str("=");
            out_bytes_ascii(Val, ValLen);
        } else {
            out_str(" [");
            out_u64(ValLen);
            out_str(" bytes redacted]");
        }
        out_str("\r\n");
    } else {
        c->CommonCount++;
        if (z_streq_n((const char *)Key, KeyLen, "boot-args") ||
            z_streq_n((const char *)Key, KeyLen, "auto-boot")) {
            out_str("  common:");
            out_bytes_ascii(Key, KeyLen);
            out_str("=");
            out_bytes_ascii(Val, ValLen);
            out_str("\r\n");
        }
    }
    return 1;
}

typedef struct _DISK_CTX {
    HANDLE Handle;
} DISK_CTX;

static int win_disk_read(void *Context, uint64_t ByteOffset, uint8_t *Buf, size_t Length)
{
    DISK_CTX *d = (DISK_CTX *)Context;
    LARGE_INTEGER pos;
    pos.QuadPart = (LONGLONG)ByteOffset;
    if (!SetFilePointerEx(d->Handle, pos, NULL, FILE_BEGIN))
        return 0;
    size_t done = 0u;
    while (done < Length) {
        DWORD chunk = (Length - done > 65536u) ? 65536u : (DWORD)(Length - done);
        DWORD got = 0u;
        if (!ReadFile(d->Handle, Buf + done, chunk, &got, NULL) || got == 0u)
            return 0;
        done += got;
    }
    return 1;
}

static int scan_apfs_candidates(APPLE_APFS_BOOT_CANDIDATE *cands, uint32_t *sectorSizeOut)
{
    HANDLE hDisk = CreateFileW(L"\\\\.\\PhysicalDrive0", GENERIC_READ,
                               FILE_SHARE_READ | FILE_SHARE_WRITE, NULL,
                               OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hDisk == INVALID_HANDLE_VALUE) {
        out_str("ERR: CreateFileW(\\\\.\\PhysicalDrive0) err=");
        out_u64(GetLastError());
        out_str("\r\n");
        return -1;
    }

    DWORD sectorSize = 4096u;
    {
        uint8_t geomBuf[256];
        DWORD ret = 0u;
        if (DeviceIoControl(hDisk, IOCTL_DISK_GET_DRIVE_GEOMETRY_EX, NULL, 0u,
                            geomBuf, sizeof(geomBuf), &ret, NULL) &&
            ret >= sizeof(DISK_GEOMETRY)) {
            const DISK_GEOMETRY *g = (const DISK_GEOMETRY *)geomBuf;
            if (g->BytesPerSector == 512u || g->BytesPerSector == 4096u)
                sectorSize = g->BytesPerSector;
        }
    }
    if (sectorSizeOut)
        *sectorSizeOut = sectorSize;

    DISK_CTX dctx = { hDisk };
    APPLE_APFS_SCRATCH *apfsScratch =
        (APPLE_APFS_SCRATCH *)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, sizeof(APPLE_APFS_SCRATCH));
    if (!apfsScratch) {
        CloseHandle(hDisk);
        out_str("ERR: HeapAlloc failed for APFS scan\r\n");
        return -1;
    }
    int nCands = AppleNvramApfsScan(win_disk_read, &dctx, sectorSize, apfsScratch,
                                    cands, APPLE_APFS_MAX_CANDIDATES);
    HeapFree(GetProcessHeap(), 0u, apfsScratch);
    CloseHandle(hDisk);
    return nCands;
}

static int find_macos_candidate(const APPLE_APFS_BOOT_CANDIDATE *cands, int nCands)
{
    int matchIdx = -1;
    int matches = 0;
    for (int i = 0; i < nCands; ++i) {
        if (cands[i].BestRole == 1u && z_starts_with(cands[i].Name, "Macintosh")) {
            matchIdx = i;
            matches++;
        }
    }
    if (matches != 1) {
        out_str("ERR: expected exactly 1 macOS SYSTEM candidate named Macintosh*, found ");
        out_u64((uint64_t)matches);
        out_str("\r\n");
        return -1;
    }
    return matchIdx;
}

static int ensure_dir(const WCHAR *path, PSECURITY_ATTRIBUTES sa)
{
    if (CreateDirectoryW(path, sa))
        return 1;
    return (GetLastError() == ERROR_ALREADY_EXISTS) ? 1 : 0;
}

typedef BOOL (WINAPI *PFN_ConvertStringSDToSDW)(LPCWSTR, DWORD, PVOID *, PULONG);
typedef BOOL (WINAPI *PFN_SetFileSecurityW)(LPCWSTR, DWORD, PVOID);

static int write_backup_file(const WCHAR *path, const uint8_t *buf, uint32_t len,
                             DWORD creationDisp, int allowExists,
                             PSECURITY_ATTRIBUTES sa,
                             PFN_SetFileSecurityW pSetSec, PVOID fileSD)
{
    HANDLE h = CreateFileW(path, GENERIC_WRITE, 0u, sa,
                           creationDisp, FILE_ATTRIBUTE_NORMAL, NULL);
    if (h == INVALID_HANDLE_VALUE) {
        if (allowExists && GetLastError() == ERROR_FILE_EXISTS) {
            (void)pSetSec(path, 0x00000004u /* DACL_SECURITY_INFORMATION */, fileSD);
            return 1;
        }
        out_str("ERR: backup CreateFileW failed err=");
        out_u64(GetLastError());
        out_str("\r\n");
        return 0;
    }

    if (!pSetSec(path, 0x00000004u /* DACL_SECURITY_INFORMATION */, fileSD)) {
        out_str("ERR: backup SetFileSecurityW failed err=");
        out_u64(GetLastError());
        out_str("\r\n");
        CloseHandle(h);
        return 0;
    }

    uint32_t off = 0u;
    int ok = 1;
    while (off < len) {
        DWORD chunk = (len - off > 65536u) ? 65536u : (len - off);
        DWORD written = 0u;
        if (!WriteFile(h, buf + off, chunk, &written, NULL) || written != chunk) {
            out_str("ERR: backup WriteFile failed err=");
            out_u64(GetLastError());
            out_str("\r\n");
            ok = 0;
            break;
        }
        off += written;
    }
    if (ok && !FlushFileBuffers(h)) {
        out_str("ERR: backup FlushFileBuffers failed err=");
        out_u64(GetLastError());
        out_str("\r\n");
        ok = 0;
    }
    CloseHandle(h);
    return ok;
}

static int backup_nvram_before_write(const uint8_t *buf, uint32_t len)
{
    static const WCHAR kBaseDir[]   = L"C:\\ProgramData\\Aurora";
    static const WCHAR kNvramDir[]  = L"C:\\ProgramData\\Aurora\\AppleNvram";
    static const WCHAR kInitFile[]  = L"C:\\ProgramData\\Aurora\\AppleNvram\\nvram-backup-initial.bin";
    static const WCHAR kLatestFile[]= L"C:\\ProgramData\\Aurora\\AppleNvram\\nvram-backup-latest.bin";
    static const WCHAR kDirSddl[]   = L"D:P(A;OICI;FA;;;SY)(A;OICI;FA;;;BA)";
    static const WCHAR kFileSddl[]  = L"D:P(A;;FA;;;SY)(A;;FA;;;BA)";

    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) {
        out_str("ERR: LoadLibraryW(advapi32.dll) failed for backup ACL\r\n");
        return 0;
    }
    PFN_ConvertStringSDToSDW pConvSD =
        (PFN_ConvertStringSDToSDW)GetProcAddress(hAdv, "ConvertStringSecurityDescriptorToSecurityDescriptorW");
    PFN_SetFileSecurityW pSetSec =
        (PFN_SetFileSecurityW)GetProcAddress(hAdv, "SetFileSecurityW");
    if (!pConvSD || !pSetSec) {
        out_str("ERR: missing advapi32 security exports for backup ACL\r\n");
        return 0;
    }

    PVOID dirSD = NULL;
    PVOID fileSD = NULL;
    int ok = 0;
    if (!pConvSD(kDirSddl, 1u /* SDDL_REVISION_1 */, &dirSD, NULL) ||
        !pConvSD(kFileSddl, 1u /* SDDL_REVISION_1 */, &fileSD, NULL)) {
        out_str("ERR: ConvertStringSD failed err=");
        out_u64(GetLastError());
        out_str("\r\n");
        goto Cleanup;
    }

    SECURITY_ATTRIBUTES dirSa;
    z_zero(&dirSa, sizeof(dirSa));
    dirSa.nLength = sizeof(dirSa);
    dirSa.lpSecurityDescriptor = dirSD;
    dirSa.bInheritHandle = FALSE;

    SECURITY_ATTRIBUTES fileSa;
    z_zero(&fileSa, sizeof(fileSa));
    fileSa.nLength = sizeof(fileSa);
    fileSa.lpSecurityDescriptor = fileSD;
    fileSa.bInheritHandle = FALSE;

    if (!ensure_dir(kBaseDir, NULL) || !ensure_dir(kNvramDir, &dirSa)) {
        out_str("ERR: failed to create backup directory err=");
        out_u64(GetLastError());
        out_str("\r\n");
        goto Cleanup;
    }
    if (!pSetSec(kNvramDir, 0x00000004u /* DACL_SECURITY_INFORMATION */, dirSD)) {
        out_str("ERR: SetFileSecurityW(dir) failed err=");
        out_u64(GetLastError());
        out_str("\r\n");
        goto Cleanup;
    }

    if (GetFileAttributesW(kInitFile) == INVALID_FILE_ATTRIBUTES) {
        if (!write_backup_file(kInitFile, buf, len, CREATE_NEW, 1, &fileSa, pSetSec, fileSD))
            goto Cleanup;
    } else if (!pSetSec(kInitFile, 0x00000004u /* DACL_SECURITY_INFORMATION */, fileSD)) {
        out_str("ERR: SetFileSecurityW(initial) failed err=");
        out_u64(GetLastError());
        out_str("\r\n");
        goto Cleanup;
    }
    if (!write_backup_file(kLatestFile, buf, len, CREATE_ALWAYS, 0, &fileSa, pSetSec, fileSD))
        goto Cleanup;

    out_str("BACKUP_OK bytes=");
    out_u64(len);
    out_str("\r\n");
    ok = 1;

Cleanup:
    if (fileSD) LocalFree(fileSD);
    if (dirSD) LocalFree(dirSD);
    return ok;
}

static int apply_nvram_var_update(int isSystem, const char *key,
                                  const char *newVal, int removeVar)
{
    HANDLE h = INVALID_HANDLE_VALUE;
    APPLE_NVRAM_INFO info;
    if (!open_nvram_and_info(&h, &info, 1))
        return 1;

    if (!info.Ready || info.ReadOnly || info.NvramSize == 0u || info.NvramSize > 0x100000ULL) {
        out_str("ERR: NVRAM device not ready or read-only (Ready=");
        out_u64(info.Ready);
        out_str(" ReadOnly=");
        out_u64(info.ReadOnly);
        out_str(" Version=");
        out_u64(info.Version);
        out_str(")\r\n");
        CloseHandle(h);
        return 2;
    }

    uint32_t nvSize = (uint32_t)info.NvramSize;
    uint32_t newValLen = (!removeVar && newVal) ? (uint32_t)z_strlen(newVal) : 0u;
    HANDLE heap = GetProcessHeap();
    uint8_t *buf = (uint8_t *)HeapAlloc(heap, 0u, nvSize);
    uint8_t *bufVerify = (uint8_t *)HeapAlloc(heap, 0u, nvSize);
    APPLE_NVRAM_WRITE_BANK_REQ *req =
        (APPLE_NVRAM_WRITE_BANK_REQ *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(*req));
    APPLE_NVRAM_PARSED *parsed =
        (APPLE_NVRAM_PARSED *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(*parsed));
    APPLE_NVRAM_PARSED *parsedAfter =
        (APPLE_NVRAM_PARSED *)HeapAlloc(heap, HEAP_ZERO_MEMORY, sizeof(*parsedAfter));

    int rc = 3;
    if (!buf || !bufVerify || !req || !parsed || !parsedAfter) {
        out_str("ERR: HeapAlloc failed\r\n");
        goto Cleanup;
    }

    if (!read_full_nvram(h, nvSize, buf) || !read_full_nvram(h, nvSize, bufVerify)) {
        rc = 4;
        goto Cleanup;
    }
    uint32_t crc1 = AppleNvramCrc32(buf, nvSize);
    uint32_t crc2 = AppleNvramCrc32(bufVerify, nvSize);
    if (crc1 != crc2) {
        out_str("ERR: pre-write double-read CRC mismatch (");
        out_hex_u64(crc1, 8);
        out_str(" != ");
        out_hex_u64(crc2, 8);
        out_str(")\r\n");
        rc = 5;
        goto Cleanup;
    }

    if (!AppleNvramParse(buf, nvSize, parsed)) {
        out_str("ERR: failed to parse live NVRAM\r\n");
        rc = 6;
        goto Cleanup;
    }

    {
        uint8_t decBuf[256];
        const uint8_t *curPtr = NULL;
        uint32_t curLen = 0u;
        int found = AppleNvramFindVar(buf, nvSize, parsed, isSystem, key,
                                      &curPtr, &curLen, decBuf, sizeof(decBuf));
        if (removeVar && !found) {
            out_str("ALREADY_CLEAR: ");
            out_str(isSystem ? "system:" : "common:");
            out_str(key);
            out_str(" not set (no flash write)\r\n");
            rc = 0;
            goto Cleanup;
        }
        if (!removeVar && found && curLen == newValLen &&
            z_streq_n((const char *)curPtr, curLen, newVal)) {
            out_str("ALREADY_SET: ");
            out_str(isSystem ? "system:" : "common:");
            out_str(key);
            out_str(" (no flash write)\r\n");
            rc = 0;
            goto Cleanup;
        }
    }

    if (!backup_nvram_before_write(buf, nvSize)) {
        rc = 7;
        goto Cleanup;
    }

    uint32_t targetBank = 0u;
    uint32_t newGen = 0u;
    if (!AppleNvramBuildNextBank(buf, nvSize, parsed, isSystem, key,
                                 (const uint8_t *)newVal, newValLen, removeVar,
                                 &targetBank, &newGen, req->Data, APPLE_NVRAM_BANK_BYTES)) {
        out_str("ERR: AppleNvramBuildNextBank failed\r\n");
        rc = 8;
        goto Cleanup;
    }

    req->BankIndex = targetBank;
    req->ExpectedActiveBank = parsed->ActiveBankIndex;
    req->ExpectedActiveGen = parsed->ActiveGeneration;
    req->NewGen = newGen;
    req->DataCrc32 = AppleNvramCrc32(req->Data, APPLE_NVRAM_BANK_BYTES);
    req->Reserved = 0u;

    APPLE_NVRAM_WRITE_BANK_RESP resp;
    z_zero(&resp, sizeof(resp));
    DWORD ret = 0u;
    if (!DeviceIoControl(h, IOCTL_APPLE_NVRAM_WRITE_BANK,
                         req, sizeof(*req), &resp, sizeof(resp), &ret, NULL) ||
        ret != sizeof(resp) ||
        resp.Verified != 1u ||
        resp.WrittenGen != newGen ||
        resp.BankIndex != targetBank) {
        out_str("ERR: IOCTL_APPLE_NVRAM_WRITE_BANK failed err=");
        out_u64(GetLastError());
        out_str(" ret="); out_u64(ret);
        out_str(" verified="); out_u64(resp.Verified);
        out_str("\r\n");
        rc = 9;
        goto Cleanup;
    }

    out_str("WriteBank="); out_u64(resp.BankIndex);
    out_str(" PrevActiveBank="); out_u64(parsed->ActiveBankIndex);
    out_str(" PrevGen="); out_u64(parsed->ActiveGeneration);
    out_str(" WrittenGen="); out_u64(resp.WrittenGen);
    out_str(" SectorsErased="); out_u64(resp.SectorsErased);
    out_str(" PagesProgrammed="); out_u64(resp.PagesProgrammed);
    out_str(" ReadbackCrc32="); out_hex_u64(resp.ReadbackCrc32, 8);
    out_str(" Verified="); out_u64(resp.Verified);
    out_str("\r\n");

    if (!read_full_nvram(h, nvSize, bufVerify)) {
        out_str("ERR: post-write readback failed\r\n");
        rc = 10;
        goto Cleanup;
    }
    if (!AppleNvramParse(bufVerify, nvSize, parsedAfter)) {
        out_str("ERR: post-write parse failed\r\n");
        rc = 11;
        goto Cleanup;
    }
    if (parsedAfter->ActiveBankIndex != targetBank ||
        parsedAfter->ActiveGeneration != newGen ||
        parsedAfter->InvalidBanks != 0u) {
        out_str("ERR: post-write metadata mismatch (active=");
        out_u64(parsedAfter->ActiveBankIndex);
        out_str(" gen="); out_u64(parsedAfter->ActiveGeneration);
        out_str(" invalid="); out_u64(parsedAfter->InvalidBanks);
        out_str(")\r\n");
        rc = 12;
        goto Cleanup;
    }

    {
        uint8_t decBuf[256];
        const uint8_t *bvPtr = NULL;
        uint32_t bvLen = 0u;
        if (!AppleNvramFindVar(bufVerify, nvSize, parsedAfter, 1, "boot-volume",
                               &bvPtr, &bvLen, decBuf, sizeof(decBuf)) || bvLen < 16u) {
            out_str("ERR: post-write system:boot-volume missing!\r\n");
            rc = 13;
            goto Cleanup;
        }

        const uint8_t *chkPtr = NULL;
        uint32_t chkLen = 0u;
        int chkFound = AppleNvramFindVar(bufVerify, nvSize, parsedAfter, isSystem, key,
                                         &chkPtr, &chkLen, decBuf, sizeof(decBuf));
        if (removeVar) {
            if (chkFound) {
                out_str("ERR: post-write variable still present after clear\r\n");
                rc = 14;
                goto Cleanup;
            }
        } else {
            if (!chkFound || chkLen != newValLen ||
                !z_streq_n((const char *)chkPtr, chkLen, newVal)) {
                out_str("ERR: post-write variable value mismatch\r\n");
                rc = 15;
                goto Cleanup;
            }
        }
    }

    out_str("POST_WRITE_VERIFY=OK\r\n");
    rc = 0;

Cleanup:
    CloseHandle(h);
    if (parsedAfter) HeapFree(heap, 0u, parsedAfter);
    if (parsed) HeapFree(heap, 0u, parsed);
    if (req) HeapFree(heap, 0u, req);
    if (bufVerify) HeapFree(heap, 0u, bufVerify);
    if (buf) HeapFree(heap, 0u, buf);
    return rc;
}

typedef struct _TOKEN_PRIVILEGES_LOCAL {
    DWORD PrivilegeCount;
    LUID  Luid;
    DWORD Attributes;
} TOKEN_PRIVILEGES_LOCAL;

typedef BOOL (WINAPI *PFN_OpenProcessToken)(HANDLE, DWORD, PHANDLE);
typedef BOOL (WINAPI *PFN_LookupPrivilegeValueW)(LPCWSTR, LPCWSTR, PLUID);
typedef BOOL (WINAPI *PFN_AdjustTokenPrivileges)(HANDLE, BOOL, TOKEN_PRIVILEGES_LOCAL *, DWORD, PVOID, PDWORD);
typedef BOOL (WINAPI *PFN_InitiateSystemShutdownExW)(LPWSTR, LPWSTR, DWORD, BOOL, BOOL, DWORD);

static int trigger_windows_reboot(void)
{
    HMODULE hAdv = LoadLibraryW(L"advapi32.dll");
    if (!hAdv) {
        out_str("ERR: LoadLibraryW(advapi32.dll) failed\r\n");
        return 20;
    }

    PFN_OpenProcessToken pOpen =
        (PFN_OpenProcessToken)GetProcAddress(hAdv, "OpenProcessToken");
    PFN_LookupPrivilegeValueW pLookup =
        (PFN_LookupPrivilegeValueW)GetProcAddress(hAdv, "LookupPrivilegeValueW");
    PFN_AdjustTokenPrivileges pAdjust =
        (PFN_AdjustTokenPrivileges)GetProcAddress(hAdv, "AdjustTokenPrivileges");
    PFN_InitiateSystemShutdownExW pShutdown =
        (PFN_InitiateSystemShutdownExW)GetProcAddress(hAdv, "InitiateSystemShutdownExW");
    if (!pOpen || !pLookup || !pAdjust || !pShutdown) {
        out_str("ERR: missing advapi32 shutdown exports\r\n");
        return 21;
    }

    HANDLE hToken = NULL;
    if (!pOpen(GetCurrentProcess(), 0x0028u /* ADJUST_PRIVILEGES | QUERY */, &hToken)) {
        out_str("ERR: OpenProcessToken err="); out_u64(GetLastError()); out_str("\r\n");
        return 22;
    }

    TOKEN_PRIVILEGES_LOCAL tp;
    z_zero(&tp, sizeof(tp));
    tp.PrivilegeCount = 1u;
    tp.Attributes = 0x00000002u; /* SE_PRIVILEGE_ENABLED */
    if (!pLookup(NULL, L"SeShutdownPrivilege", &tp.Luid)) {
        out_str("ERR: LookupPrivilegeValueW err="); out_u64(GetLastError()); out_str("\r\n");
        CloseHandle(hToken);
        return 23;
    }

    if (!pAdjust(hToken, FALSE, &tp, 0u, NULL, NULL) || GetLastError() != ERROR_SUCCESS) {
        out_str("ERR: AdjustTokenPrivileges err="); out_u64(GetLastError()); out_str("\r\n");
        CloseHandle(hToken);
        return 24;
    }
    CloseHandle(hToken);

    WCHAR msg[] = L"aurora-bless: rebooting to macOS";
    if (!pShutdown(NULL, msg, 0u, FALSE, TRUE, 0x80000004u /* MAJOR_OTHER | PLANNED */)) {
        out_str("ERR: InitiateSystemShutdownExW err="); out_u64(GetLastError()); out_str("\r\n");
        return 25;
    }

    out_str("REBOOT_INITIATED=1\r\n");
    return 0;
}

static int cmd_set_candidate(const char *key, int useMacosAuto, uint32_t oneBasedIndex, int doReboot)
{
    APPLE_APFS_BOOT_CANDIDATE *cands =
        (APPLE_APFS_BOOT_CANDIDATE *)HeapAlloc(
            GetProcessHeap(), HEAP_ZERO_MEMORY,
            sizeof(APPLE_APFS_BOOT_CANDIDATE) * APPLE_APFS_MAX_CANDIDATES);
    if (!cands) {
        out_str("ERR: HeapAlloc failed for APFS candidates\r\n");
        return 1;
    }

    uint32_t sectorSize = 4096u;
    int nCands = scan_apfs_candidates(cands, &sectorSize);
    if (nCands <= 0) {
        HeapFree(GetProcessHeap(), 0u, cands);
        out_str("ERR: no APFS boot candidates found\r\n");
        return 2;
    }

    int idx = -1;
    if (useMacosAuto) {
        idx = find_macos_candidate(cands, nCands);
    } else {
        if (oneBasedIndex == 0u || oneBasedIndex > (uint32_t)nCands) {
            out_str("ERR: candidate index out of range (1..");
            out_u64((uint64_t)nCands);
            out_str(")\r\n");
            HeapFree(GetProcessHeap(), 0u, cands);
            return 3;
        }
        idx = (int)(oneBasedIndex - 1u);
    }

    if (idx < 0) {
        HeapFree(GetProcessHeap(), 0u, cands);
        return 4;
    }

    char targetBoot[256];
    z_zero(targetBoot, sizeof(targetBoot));
    size_t bLen = z_strlen(cands[idx].BootString);
    if (bLen < 16u || bLen >= sizeof(targetBoot)) {
        out_str("ERR: invalid candidate boot string\r\n");
        HeapFree(GetProcessHeap(), 0u, cands);
        return 5;
    }
    memcpy(targetBoot, cands[idx].BootString, bLen + 1u);

    out_str("Target: ["); out_u64((uint64_t)(idx + 1));
    out_str("] part="); out_u64(cands[idx].GptPartNumber);
    out_str(" name=\""); out_str(cands[idx].Name);
    out_str("\" key=system:"); out_str(key);
    out_str("\r\n  "); out_str(targetBoot); out_str("\r\n");
    HeapFree(GetProcessHeap(), 0u, cands);

    int rc = apply_nvram_var_update(1, key, targetBoot, 0);
    if (rc != 0)
        return rc;
    if (doReboot)
        return trigger_windows_reboot();
    return 0;
}

static int cmd_info(void)
{
    HANDLE h = INVALID_HANDLE_VALUE;
    APPLE_NVRAM_INFO info;
    if (!open_nvram_and_info(&h, &info, 0))
        return 1;
    print_info(&info);
    CloseHandle(h);
    return info.Ready ? 0 : 2;
}

static int cmd_status(void)
{
    HANDLE h = INVALID_HANDLE_VALUE;
    APPLE_NVRAM_INFO info;
    if (!open_nvram_and_info(&h, &info, 0))
        return 1;
    print_info(&info);
    if (!info.Ready || info.NvramSize == 0u || info.NvramSize > 0x100000ULL) {
        out_str("ERR: NVRAM device not ready\r\n");
        CloseHandle(h);
        return 2;
    }

    uint32_t nvSize = (uint32_t)info.NvramSize;
    uint8_t *buf1 = (uint8_t *)HeapAlloc(GetProcessHeap(), 0u, nvSize);
    uint8_t *buf2 = (uint8_t *)HeapAlloc(GetProcessHeap(), 0u, nvSize);
    if (!buf1 || !buf2) {
        out_str("ERR: HeapAlloc failed\r\n");
        if (buf1) HeapFree(GetProcessHeap(), 0u, buf1);
        if (buf2) HeapFree(GetProcessHeap(), 0u, buf2);
        CloseHandle(h);
        return 3;
    }

    int ok = read_full_nvram(h, nvSize, buf1) && read_full_nvram(h, nvSize, buf2);
    CloseHandle(h);
    if (!ok) {
        HeapFree(GetProcessHeap(), 0u, buf1);
        HeapFree(GetProcessHeap(), 0u, buf2);
        return 4;
    }

    uint32_t crc1 = AppleNvramCrc32(buf1, nvSize);
    uint32_t crc2 = AppleNvramCrc32(buf2, nvSize);
    out_str("Read1Crc32="); out_hex_u64(crc1, 8);
    out_str(" Read2Crc32="); out_hex_u64(crc2, 8);
    out_str(" READ_VERIFY_CRC_MATCH=");
    out_str(crc1 == crc2 ? "YES\r\n" : "NO\r\n");
    HeapFree(GetProcessHeap(), 0u, buf2);

    APPLE_NVRAM_PARSED parsed;
    if (!AppleNvramParse(buf1, nvSize, &parsed)) {
        out_str("ERR: AppleNvramParse failed (neither v3 nor v1/v2 valid)\r\n");
        out_str("First32Bytes=");
        for (uint32_t i = 0u; i < 32u; ++i) {
            out_hex_byte(buf1[i]);
            if (i != 31u) out_str(" ");
        }
        out_str("\r\n");
        HeapFree(GetProcessHeap(), 0u, buf1);
        return 5;
    }

    out_str("NvramFormat=");
    out_str(parsed.Format == AppleNvramFormatV3 ? "v3" : "v1v2");
    out_str(" BankCount="); out_u64(parsed.BankCount);
    out_str(" Valid="); out_u64(parsed.ValidBanks);
    out_str(" Empty="); out_u64(parsed.EmptyBanks);
    out_str(" Invalid="); out_u64(parsed.InvalidBanks);
    out_str(" ActiveBank="); out_u64(parsed.ActiveBankIndex);
    out_str(" ActiveGen="); out_u64(parsed.ActiveGeneration);
    out_str("\r\n");

    for (uint32_t i = 0u; i < parsed.BankCount; ++i) {
        const APPLE_NVRAM_BANK_INFO *b = &parsed.Banks[i];
        out_str("  bank["); out_u64(i); out_str("] off="); out_hex_u64(b->Offset, 6);
        out_str(" status=");
        out_str(b->Status == AppleNvramBankValid ? "Valid" :
                (b->Status == AppleNvramBankEmpty ? "Empty" : "Invalid"));
        if (b->Status == AppleNvramBankValid) {
            out_str(" gen="); out_u64(b->Generation);
            out_str(" activeVars="); out_u64(b->ActiveVarCount);
            out_str("/"); out_u64(b->TotalVarCount);
            out_str(" sysUsed="); out_u64(b->SystemUsed);
            out_str("/"); out_u64(b->SystemLimit);
            out_str(" comUsed="); out_u64(b->CommonUsed);
            out_str("/"); out_u64(b->CommonLimit);
            if (i == parsed.ActiveBankIndex)
                out_str(" *ACTIVE*");
        }
        out_str("\r\n");
    }

    out_str("ActiveVariables:\r\n");
    ENUM_PRINT_CTX ep;
    z_zero(&ep, sizeof(ep));
    (void)AppleNvramEnumVars(buf1, nvSize, &parsed, enum_print_cb, &ep);
    out_str("VarCounts: system="); out_u64(ep.SystemCount);
    out_str(" common="); out_u64(ep.CommonCount);
    out_str("\r\n");

    char bootVol[256];
    char altBootVol[256];
    uint8_t decBuf[256];
    const uint8_t *vPtr = NULL;
    uint32_t vLen = 0u;
    z_zero(bootVol, sizeof(bootVol));
    z_zero(altBootVol, sizeof(altBootVol));

    if (AppleNvramFindVar(buf1, nvSize, &parsed, 1, "boot-volume",
                          &vPtr, &vLen, decBuf, sizeof(decBuf) - 1u)) {
        memcpy(bootVol, vPtr, vLen);
        bootVol[vLen] = '\0';
    }
    if (AppleNvramFindVar(buf1, nvSize, &parsed, 1, "alt-boot-volume",
                          &vPtr, &vLen, decBuf, sizeof(decBuf) - 1u)) {
        memcpy(altBootVol, vPtr, vLen);
        altBootVol[vLen] = '\0';
    }

    HeapFree(GetProcessHeap(), 0u, buf1);

    /* Scan APFS containers on \\.\PhysicalDrive0 (read-only). */
    APPLE_APFS_BOOT_CANDIDATE *cands =
        (APPLE_APFS_BOOT_CANDIDATE *)HeapAlloc(
            GetProcessHeap(), HEAP_ZERO_MEMORY,
            sizeof(APPLE_APFS_BOOT_CANDIDATE) * APPLE_APFS_MAX_CANDIDATES);
    if (!cands) {
        out_str("ERR: HeapAlloc failed for APFS scan\r\n");
        return 7;
    }
    uint32_t sectorSize = 4096u;
    int nCands = scan_apfs_candidates(cands, &sectorSize);

    out_str("ApfsCandidates (sector="); out_u64(sectorSize); out_str("): ");
    if (nCands < 0) {
        HeapFree(GetProcessHeap(), 0u, cands);
        out_str("SCAN_FAILED\r\n");
        return 7;
    }
    out_u64((uint64_t)nCands);
    out_str("\r\n");

    int matchedBoot = 0;
    for (int i = 0; i < nCands; ++i) {
        int isDefault = (bootVol[0] != '\0' &&
                         z_streq_n(bootVol, (uint32_t)z_strlen(bootVol), cands[i].BootString));
        int isNext = (altBootVol[0] != '\0' &&
                      z_streq_n(altBootVol, (uint32_t)z_strlen(altBootVol), cands[i].BootString));
        if (isDefault)
            matchedBoot = 1;
        out_str(isDefault ? "  * " : "    ");
        out_str("["); out_u64((uint64_t)(i + 1)); out_str("] part=");
        out_u64(cands[i].GptPartNumber);
        out_str(" name=\""); out_str(cands[i].Name);
        out_str("\" role="); out_u64(cands[i].BestRole);
        out_str(" vols="); out_u64(cands[i].VolumeCount);
        if (isNext)
            out_str(" (NEXT)");
        out_str("\r\n        ");
        out_str(cands[i].BootString);
        out_str("\r\n");
    }

    HeapFree(GetProcessHeap(), 0u, cands);
    out_str("BOOT_VOLUME_MATCH=");
    out_str(matchedBoot ? "YES\r\n" : "NO\r\n");
    return (crc1 == crc2 && matchedBoot) ? 0 : 8;
}

/* -------------------------------------------------------------------------- */
/* Entry point                                                                */
/* -------------------------------------------------------------------------- */

void mainCRTStartup(void)
{
    WCHAR cmdBuf[1024];
    WCHAR *argv[8];
    int argc = 0;
    const WCHAR *src = GetCommandLineW();
    size_t i = 0u;
    while (src && src[i] != L'\0' && i + 1u < 1024u) {
        cmdBuf[i] = src[i];
        i++;
    }
    cmdBuf[i] = L'\0';

    WCHAR *p = cmdBuf;
    while (*p != L'\0' && argc < 8) {
        while (*p == L' ' || *p == L'\t')
            p++;
        if (*p == L'\0')
            break;
        if (*p == L'"') {
            p++;
            argv[argc++] = p;
            while (*p != L'\0' && *p != L'"')
                p++;
            if (*p == L'"')
                *p++ = L'\0';
        } else {
            argv[argc++] = p;
            while (*p != L'\0' && *p != L' ' && *p != L'\t')
                p++;
            if (*p != L'\0')
                *p++ = L'\0';
        }
    }

    int rc = 1;
    if (argc >= 3 && z_wstreq(argv[1], L"--install-root")) {
        rc = cmd_install_root(argv[2]);
    } else if (argc >= 2 && z_wstreq(argv[1], L"info")) {
        rc = cmd_info();
    } else if (argc >= 2 && (z_wstreq(argv[1], L"status") || z_wstreq(argv[1], L"list"))) {
        rc = cmd_status();
    } else if (argc >= 2 && z_wstreq(argv[1], L"set-next-macos")) {
        rc = cmd_set_candidate("alt-boot-volume", 1, 0u, 0);
    } else if (argc >= 3 && z_wstreq(argv[1], L"set-next")) {
        uint32_t idx = 0u;
        if (!z_parse_u32(argv[2], &idx)) {
            out_str("ERR: invalid index\r\n");
            rc = 1;
        } else {
            rc = cmd_set_candidate("alt-boot-volume", 0, idx, 0);
        }
    } else if (argc >= 2 && z_wstreq(argv[1], L"clear-next")) {
        rc = apply_nvram_var_update(1, "alt-boot-volume", NULL, 1);
    } else if (argc >= 2 && z_wstreq(argv[1], L"set-default-macos")) {
        rc = cmd_set_candidate("boot-volume", 1, 0u, 0);
    } else if (argc >= 3 && z_wstreq(argv[1], L"set-default")) {
        uint32_t idx = 0u;
        if (!z_parse_u32(argv[2], &idx)) {
            out_str("ERR: invalid index\r\n");
            rc = 1;
        } else {
            rc = cmd_set_candidate("boot-volume", 0, idx, 0);
        }
    } else if (argc >= 2 && z_wstreq(argv[1], L"reboot-macos")) {
        int persistent = (argc >= 3 && z_wstreq(argv[2], L"--persistent")) ? 1 : 0;
        rc = cmd_set_candidate(persistent ? "boot-volume" : "alt-boot-volume", 1, 0u, 1);
    } else {
        out_str("Usage: aurora-bless.exe --install-root <inf_path> | info | status | list | set-next-macos | set-next <idx> | clear-next | set-default-macos | set-default <idx> | reboot-macos [--persistent]\r\n");
        rc = 1;
    }

    ExitProcess((UINT)rc);
}
