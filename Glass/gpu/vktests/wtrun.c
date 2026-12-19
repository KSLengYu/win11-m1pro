/* SPDX-License-Identifier: MIT */
/*
 * wtrun -- run one program with its stdout and stderr on write-through files.
 *
 * wtrun starts its child with a plain CreateProcessW in its own session, on its own token and the default desktop. No token arguments, no lpDesktop, no session or window-station options, now or later.
 *
 * Why: a bugcheck in the driver loses whatever is still in a pipe or in the
 * file cache, so a child's output captured the usual way (a pipe read by
 * ssh/PowerShell, or a cached file) can vanish with the machine. wtrun opens
 * both output files itself with FILE_FLAG_WRITE_THROUGH, so every WriteFile
 * the child makes to its stdout/stderr is on the disk when the call returns
 * (vkcube additionally FlushFileBuffers its std handles after each line when
 * they are disk files, which commits the file size too).
 *
 * Usage:
 *   wtrun --stdout FILE --stderr FILE [--kill-after-ms N] -- PROGRAM [ARGS...]
 *
 *   --stdout/--stderr  created (truncated), write-through, inheritable; they
 *                      must be two different files
 *   --kill-after-ms N  TerminateProcess(child, 137) if it is still running
 *                      after N ms (the hard-kill test)
 *   PROGRAM [ARGS...]  everything after `--`, passed to CreateProcessW as the
 *                      command line exactly as typed (quoting preserved);
 *                      PROGRAM is found the CreateProcessW way (wtrun's own
 *                      folder first, then the current folder, system, PATH)
 *
 * The child's stdin is NUL. wtrun writes nothing itself except ONE JSON line on
 * its own stdout when the child has ended:
 *   {"wtrun":1,"pid":N,"exit_code":N,"exit_code_hex":"0x...","killed":false,
 *    "kill_after_ms":null,"elapsed_ms":N,"stdout":"...","stderr":"..."}
 * or, if wtrun itself failed, {"wtrun":1,"error":"...","win32_error":N}.
 *
 * Exit status: the child's exit code; 125 if wtrun itself failed.
 *
 * Build: ARM64 via llvm-mingw (`make wtrun-arm64.exe`), imports KERNEL32 and
 * the UCRT only. SPDX-License-Identifier: MIT
 */
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <stdio.h>
#include <string.h>
#include <wchar.h>

#define ARG_MAX_W 32768

static wchar_t g_tok[ARG_MAX_W];
static wchar_t g_out_path[ARG_MAX_W];
static wchar_t g_err_path[ARG_MAX_W];
static wchar_t g_cmd[ARG_MAX_W];

/* The one line wtrun writes. */
static void emit(const char *json)
{
    HANDLE h = GetStdHandle(STD_OUTPUT_HANDLE);
    DWORD put;
    if (h == NULL || h == INVALID_HANDLE_VALUE) return;
    WriteFile(h, json, (DWORD)strlen(json), &put, NULL);
    WriteFile(h, "\r\n", 2, &put, NULL);
    if (GetFileType(h) == FILE_TYPE_DISK) FlushFileBuffers(h);
}

static int fail(const char *what, DWORD err)
{
    char json[512];
    snprintf(json, sizeof json, "{\"wtrun\":1,\"error\":\"%s\",\"win32_error\":%lu}",
             what, (unsigned long)err);
    emit(json);
    return 125;
}

/* UTF-8, JSON-escaped. */
static void json_path(const wchar_t *w, char *out, size_t cap)
{
    static char u8[ARG_MAX_W * 3];
    size_t n = 0;
    if (!WideCharToMultiByte(CP_UTF8, 0, w, -1, u8, sizeof u8, NULL, NULL)) u8[0] = '\0';
    for (const char *s = u8; *s && n + 3 < cap; s++) {
        if (*s == '\\' || *s == '"') out[n++] = '\\';
        out[n++] = *s;
    }
    out[n] = '\0';
}

/* One argument by the MSVC/CommandLineToArgvW rules: 2n backslashes before a
 * quote give n backslashes and toggle quoting, 2n+1 give n and a literal
 * quote, other backslashes are literal, "" inside quotes is a literal quote.
 * The program name (first) only honours quotes. Returns the position after
 * the argument, or NULL when there is none. */
static const wchar_t *next_arg(const wchar_t *p, wchar_t *out, size_t cap, int first)
{
    size_t n = 0;
    int inq = 0;
#define PUT(c) do { if (n + 1 < cap) out[n++] = (c); } while (0)
    while (*p == L' ' || *p == L'\t') p++;
    if (!*p) return NULL;
    if (first) {
        if (*p == L'"') {
            for (p++; *p && *p != L'"'; p++) PUT(*p);
            if (*p) p++;
        } else {
            for (; *p && *p != L' ' && *p != L'\t'; p++) PUT(*p);
        }
        out[n] = 0;
        return p;
    }
    while (*p && (inq || (*p != L' ' && *p != L'\t'))) {
        if (*p == L'\\') {
            size_t bs = 0;
            while (p[bs] == L'\\') bs++;
            if (p[bs] == L'"') {
                for (size_t k = 0; k < bs / 2; k++) PUT(L'\\');
                p += bs;
                if (bs % 2) { PUT(L'"'); p++; }
            } else {
                for (size_t k = 0; k < bs; k++) PUT(L'\\');
                p += bs;
            }
        } else if (*p == L'"') {
            if (inq && p[1] == L'"') { PUT(L'"'); p += 2; }
            else { inq = !inq; p++; }
        } else {
            PUT(*p);
            p++;
        }
    }
#undef PUT
    out[n] = 0;
    return p;
}

int main(void)
{
    const wchar_t *p = GetCommandLineW();
    const wchar_t *child = NULL;
    DWORD kill_ms = 0;
    int have_kill = 0;

    g_out_path[0] = g_err_path[0] = 0;
    p = next_arg(p, g_tok, ARG_MAX_W, 1);              /* wtrun itself */
    while (p && (p = next_arg(p, g_tok, ARG_MAX_W, 0)) != NULL) {
        if (!wcscmp(g_tok, L"--")) {
            while (*p == L' ' || *p == L'\t') p++;
            child = p;
            break;
        } else if (!wcscmp(g_tok, L"--stdout")) {
            if (!(p = next_arg(p, g_out_path, ARG_MAX_W, 0))) break;
        } else if (!wcscmp(g_tok, L"--stderr")) {
            if (!(p = next_arg(p, g_err_path, ARG_MAX_W, 0))) break;
        } else if (!wcscmp(g_tok, L"--kill-after-ms")) {
            wchar_t *end;
            if (!(p = next_arg(p, g_tok, ARG_MAX_W, 0))) break;
            kill_ms = (DWORD)wcstoul(g_tok, &end, 10);
            if (*end || !g_tok[0] || kill_ms == 0) return fail("--kill-after-ms needs N >= 1", 0);
            have_kill = 1;
        } else {
            return fail("usage: wtrun --stdout FILE --stderr FILE [--kill-after-ms N] -- PROGRAM [ARGS...]", 0);
        }
    }
    if (!child || !*child || !g_out_path[0] || !g_err_path[0])
        return fail("usage: wtrun --stdout FILE --stderr FILE [--kill-after-ms N] -- PROGRAM [ARGS...]", 0);
    if (wcslen(child) >= ARG_MAX_W) return fail("command line too long", 0);
    wcscpy(g_cmd, child);                               /* CreateProcessW may write to it */

    SECURITY_ATTRIBUTES sa;
    memset(&sa, 0, sizeof sa);
    sa.nLength = sizeof sa;
    sa.bInheritHandle = TRUE;
    HANDLE hout = CreateFileW(g_out_path, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (hout == INVALID_HANDLE_VALUE) return fail("CreateFileW --stdout", GetLastError());
    HANDLE herr = CreateFileW(g_err_path, GENERIC_WRITE, FILE_SHARE_READ, &sa, CREATE_ALWAYS,
                              FILE_ATTRIBUTE_NORMAL | FILE_FLAG_WRITE_THROUGH, NULL);
    if (herr == INVALID_HANDLE_VALUE) return fail("CreateFileW --stderr", GetLastError());
    HANDLE hin = CreateFileW(L"NUL", GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE, &sa,
                             OPEN_EXISTING, FILE_ATTRIBUTE_NORMAL, NULL);
    if (hin == INVALID_HANDLE_VALUE) return fail("CreateFileW NUL", GetLastError());

    STARTUPINFOW si;
    PROCESS_INFORMATION pi;
    memset(&si, 0, sizeof si);
    memset(&pi, 0, sizeof pi);
    si.cb = sizeof si;
    si.dwFlags = STARTF_USESTDHANDLES;
    si.hStdInput = hin;
    si.hStdOutput = hout;
    si.hStdError = herr;
    /* si.lpDesktop stays NULL; see the header. */

    ULONGLONG t0 = GetTickCount64();
    if (!CreateProcessW(NULL, g_cmd, NULL, NULL, TRUE, 0, NULL, NULL, &si, &pi))
        return fail("CreateProcessW", GetLastError());
    /* The child holds the only handles it needs; ours would keep nothing alive. */
    CloseHandle(pi.hThread);
    CloseHandle(hin);
    CloseHandle(hout);
    CloseHandle(herr);

    int killed = 0;
    DWORD w = WaitForSingleObject(pi.hProcess, have_kill ? kill_ms : INFINITE);
    if (w == WAIT_TIMEOUT) {
        if (!TerminateProcess(pi.hProcess, 137)) return fail("TerminateProcess", GetLastError());
        killed = 1;
        WaitForSingleObject(pi.hProcess, INFINITE);
    } else if (w != WAIT_OBJECT_0) {
        return fail("WaitForSingleObject", GetLastError());
    }
    DWORD code = 0;
    if (!GetExitCodeProcess(pi.hProcess, &code)) return fail("GetExitCodeProcess", GetLastError());
    ULONGLONG elapsed = GetTickCount64() - t0;
    CloseHandle(pi.hProcess);

    static char jout[ARG_MAX_W * 3], jerr[ARG_MAX_W * 3], json[ARG_MAX_W * 7];
    char kill_txt[32];
    json_path(g_out_path, jout, sizeof jout);
    json_path(g_err_path, jerr, sizeof jerr);
    if (have_kill) snprintf(kill_txt, sizeof kill_txt, "%lu", (unsigned long)kill_ms);
    else snprintf(kill_txt, sizeof kill_txt, "null");
    snprintf(json, sizeof json,
             "{\"wtrun\":1,\"pid\":%lu,\"exit_code\":%lu,\"exit_code_hex\":\"0x%08lX\",\"killed\":%s,"
             "\"kill_after_ms\":%s,\"elapsed_ms\":%llu,\"stdout\":\"%s\",\"stderr\":\"%s\"}",
             (unsigned long)pi.dwProcessId, (unsigned long)code, (unsigned long)code,
             killed ? "true" : "false", kill_txt, (unsigned long long)elapsed, jout, jerr);
    emit(json);
    return (int)code;
}
