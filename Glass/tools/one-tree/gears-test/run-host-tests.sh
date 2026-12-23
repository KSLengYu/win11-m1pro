#!/bin/sh
# SPDX-License-Identifier: MIT
#
# The dry run of the gears test program, on this Mac: one check per row of
# FAILURE-MODES.md marked "host" or "source". It cannot draw: nothing here
# touches a GPU.
#
#   1. Source checks on main.c, window.c (the Windows part, which needs
#      windows.h and cannot run here), gears_core.c, build.sh and README.md:
#      the rows marked "source". Comments are removed first, line numbers
#      kept.
#   2. gears_core_tests.c with gears_core.c and ../offscreen-test/otest_core.c,
#      /usr/bin/cc -std=c11 -Wall -Wextra -Werror; it reads the two fxc
#      containers of umd/vendor/triton/tritonBlitShaders.h as reference data.
#   3. The same under ASan/UBSan.
#
# Writes only under a fresh folder in $TMPDIR. Exit 0 only when all pass.

set -u

here=$(cd "$(dirname "$0")" && pwd)
repo=$(cd "$here/../../.." && pwd)
core=$here/gears_core.c
otest=$here/../offscreen-test/otest_core.c
fxc=$repo/umd/vendor/triton/tritonBlitShaders.h

out=$(mktemp -d "${TMPDIR:-/tmp}/aurora-gears-tests.XXXXXX")
cleanup() { rm -rf "$out"; }
trap cleanup EXIT HUP INT TERM

failed=0
nsrc=0
ok() { nsrc=$((nsrc + 1)); echo "source row $1: OK ($2)"; }
bad() { nsrc=$((nsrc + 1)); echo "source row $1: FAIL ($2)"; failed=1; }

# C text without comments (string literals kept; line numbers kept).
strip() {
    /usr/bin/perl -0777 -pe 's{/\*.*?\*/}{ (my $c = $&) =~ tr/\n//cd; $c }gse; s{//[^\n]*}{}g' "$1"
}

# The body of a function defined as "name(" at the start of a line.
body() {
    awk -v f="$1" 'index($0, f "(") == 1 { on = 1 } on { print } on && /^}$/ { exit }' "$2"
}

# The line number of the first line matching a fixed string, empty when none.
at() {
    grep -n -F -- "$1" "$2" | head -1 | cut -d: -f1
}

main=$here/main.c
win=$here/window.c
if [ ! -s "$main" ] || [ ! -s "$win" ] || [ ! -s "$core" ]; then
    bad 0 "main.c, window.c or gears_core.c missing"
else
    strip "$main" > "$out/main.c"
    strip "$win" > "$out/window.c"
    strip "$core" > "$out/core.c"
    m=$out/main.c
    w=$out/window.c
    body wmain "$m" > "$out/wmain.c"
    body setup_chain "$m" > "$out/setup.c"
    body fail_dev "$m" > "$out/fail_dev.c"

    # Row 1: the watchdog starts before anything is loaded; TerminateProcess only.
    case $(grep 'CreateThread(' "$m" | head -1) in
        *watchdog*) wdok=1 ;;
        *) wdok=0 ;;
    esac
    sw=$(at 'start_watchdog();' "$out/wmain.c")
    sc=$(at 'setup_chain(' "$out/wmain.c")
    ls=$(at 'load_system();' "$out/setup.c")
    if [ "$wdok" -eq 1 ] && [ -n "$sw" ] && [ -n "$sc" ] && [ "$sw" -lt "$sc" ] && [ -n "$ls" ]; then
        ok 1 "the watchdog thread starts (wmain line $sw) before setup_chain() (line $sc), which loads"
    else
        bad 1 "watchdog CreateThread, start_watchdog() ${sw:-?} before setup_chain() ${sc:-?}, load_system() in it ${ls:-?}"
    fi
    if grep -q 'TerminateProcess(GetCurrentProcess()' "$m" && ! grep -q 'ExitProcess' "$m" "$w"; then
        ok 1 "TerminateProcess on its own process; no ExitProcess"
    else
        bad 1 "TerminateProcess missing or ExitProcess present"
    fi

    # Row 3: tmp files renamed into place.
    mv_all=$(grep -c 'MoveFileExW(' "$m")
    mv_good=$(grep 'MoveFileExW(' "$m" | grep -c 'MOVEFILE_REPLACE_EXISTING')
    if [ "$mv_all" -ge 1 ] && [ "$mv_all" -eq "$mv_good" ] && grep -q 'L"\.tmp"' "$m" && grep -q 'L"\.wd\.tmp"' "$m"; then
        ok 3 "$mv_all MoveFileExW call(s), all MOVEFILE_REPLACE_EXISTING; .tmp and .wd.tmp"
    else
        bad 3 "MoveFileExW $mv_all, with REPLACE_EXISTING $mv_good, or .tmp/.wd.tmp missing"
    fi

    # Row 5: create-only: the folder is made, nothing deleted.
    body prepare_output "$m" > "$out/prep.c"
    po=$(at 'prepare_output();' "$out/wmain.c")
    if grep -q 'CreateDirectoryW(g_dir' "$out/prep.c" && ! grep -q 'DeleteFileW\|RemoveDirectory' "$m" "$w" &&
       [ -n "$po" ] && [ -n "$sc" ] && [ "$po" -lt "$sc" ]; then
        ok 5 "CreateDirectoryW of the --out folder in prepare_output() (before setup_chain); no DeleteFileW"
    else
        bad 5 "CreateDirectoryW(g_dir in prepare_output(), its call before setup_chain(), or a DeleteFileW"
    fi

    # Row 6: crash handlers before the arguments and again after the device; the core allocates and prints nothing.
    body install_crash_handlers "$m" > "$out/inst.c"
    i1=$(at 'install_crash_handlers();' "$out/wmain.c")
    pa=$(at 'gears_parse_args(' "$out/wmain.c")
    i2=$(at 'install_crash_handlers();' "$out/setup.c")
    cd_=$(at 'g_create_device(' "$out/setup.c")
    if grep -q 'SetUnhandledExceptionFilter(on_crash)' "$out/inst.c" && grep -q 'signal(SIGABRT, on_abort)' "$out/inst.c" &&
       [ -n "$i1" ] && [ -n "$pa" ] && [ "$i1" -lt "$pa" ] && [ -n "$i2" ] && [ -n "$cd_" ] && [ "$i2" -gt "$cd_" ]; then
        ok 6 "filter and SIGABRT installed before the arguments and again after the device"
    else
        bad 6 "crash handlers: installer, or its calls before gears_parse_args() / after g_create_device()"
    fi
    if grep -Eq '(^|[^_[:alnum:]])(malloc|calloc|realloc|free|strdup|printf|sprintf|snprintf|vsnprintf|fprintf|puts|fputs)[[:space:]]*\(' "$out/core.c"; then
        bad 6 "gears_core.c calls the heap or the printf family"
    else
        ok 6 "gears_core.c: no heap, no printf family"
    fi

    # Row 7: in the device sections every FAILED() goes to the one helper that asks GetDeviceRemovedReason.
    for f in main window; do
        src=$here/$f.c
        b=$(grep -n 'GEARS-DEVICE-SECTION-BEGIN' "$src" | cut -d: -f1)
        e=$(grep -n 'GEARS-DEVICE-SECTION-END' "$src" | cut -d: -f1)
        if [ -n "$b" ] && [ -n "$e" ] && [ "$b" -lt "$e" ]; then
            sed -n "${b},${e}p" "$out/$f.c" > "$out/section-$f.c"
            nf=$(grep -c 'FAILED(' "$out/section-$f.c")
            nd=$(grep 'FAILED(' "$out/section-$f.c" | grep -c 'fail_dev(\|shader_fail(\|gears_win_end(GEARS_END_DEVICE_CALL')
            if [ "$nf" -ge 3 ] && [ "$nf" -eq "$nd" ]; then
                ok 7 "$f.c device section: $nf FAILED() checks, all to the one classifying helper"
            else
                bad 7 "$f.c device section: $nf FAILED() checks, $nd to the one classifying helper"
            fi
        else
            bad 7 "$f.c: device section markers not found"
        fi
    done
    if grep -q 'GetDeviceRemovedReason' "$out/fail_dev.c"; then
        ok 7 "fail_dev() calls GetDeviceRemovedReason"
    else
        bad 7 "fail_dev() does not call GetDeviceRemovedReason"
    fi

    # Row 8: every Map is DO_NOT_WAIT; the poll goes through the shared classification.
    maps=$(grep -c '_Map(' "$m")
    mapsdnw=$(grep '_Map(' "$m" | grep -c 'D3D11_MAP_FLAG_DO_NOT_WAIT')
    if [ "$maps" -ge 1 ] && [ "$maps" -eq "$mapsdnw" ] && ! grep -q '_Map(' "$w" && grep -q 'otest_classify_poll(' "$m"; then
        ok 8 "$maps Map call(s), all DO_NOT_WAIT, polled through otest_classify_poll()"
    else
        bad 8 "Map calls $maps, with DO_NOT_WAIT $mapsdnw, or no otest_classify_poll()"
    fi

    # Row 9: the flush flag on the line before the one Flush call.
    body frame_through "$m" > "$out/frame.c"
    fl=$(at 'g_flushed = 1;' "$out/frame.c")
    fc=$(at 'ID3D11DeviceContext_Flush(' "$out/frame.c")
    nfl=$(grep -c 'g_flushed = 1;' "$out/frame.c")
    nfc=$(cat "$m" "$w" | grep -c 'ID3D11DeviceContext_Flush(')
    if [ -n "$fl" ] && [ -n "$fc" ] && [ "$nfl" -eq 1 ] && [ "$nfc" -eq 1 ] && [ $((fc - fl)) -eq 1 ] &&
       grep -q 'otest_classify_failure(.*g_flushed)' "$out/fail_dev.c" && grep -q 'otest_wait_outcome(' "$m"; then
        ok 9 "frame_through() (modes 1 and 3): g_flushed = 1 on the line before the one Flush; fail_dev() passes it; otest_wait_outcome()"
    else
        bad 9 "flush flag (line ${fl:-?}, Flush ${fc:-?}, $nfl sets, $nfc Flush calls) or its use"
    fi

    # Rows 10, 11: the off-screen test's adapter and path rules, shared.
    if grep -q 'otest_umd_path_ours(' "$m" && grep -q 'otest_adapter_verdict(' "$m" && grep -q 'otest_path_equal(' "$m"; then
        ok 10 "otest_umd_path_ours, otest_adapter_verdict and otest_path_equal decide the adapter and the DLL"
    else
        bad 10 "the shared adapter and path rules are not all used"
    fi

    # Row 12: System32 by full path only; module paths read; d3dcompiler_47.dll included in preloaded check and System32 loader.
    lw=$(cat "$m" "$w" | grep -c 'LoadLibraryExW(')
    lws=$(cat "$m" "$w" | grep 'LoadLibraryExW(' | grep -c 'LOAD_LIBRARY_SEARCH_SYSTEM32')
    body check_not_preloaded "$m" > "$out/preloaded.c"
    if [ "$lw" -ge 1 ] && [ "$lw" -eq "$lws" ] && ! grep -Eq 'LoadLibrary(A|W|ExA)?[[:space:]]*\(' "$m" "$w" &&
       ! grep -Eq 'SetDefaultDllDirectories|SetDllDirectory|AddDllDirectory' "$m" "$w" &&
       grep -q 'GetModuleFileNameW(' "$m" && grep -q 'L"d3dcompiler_47.dll"' "$out/preloaded.c" &&
       ! grep -Eq 'ld3dcompiler' "$here/build.sh" 2>/dev/null; then
        ok 12 "$lw LoadLibraryExW call(s), all SEARCH_SYSTEM32; module paths read; d3dcompiler_47.dll checked against preload and not statically linked"
    else
        bad 12 "LoadLibraryExW $lw / SYSTEM32 $lws, another load form, a search-order change, or d3dcompiler_47.dll preload/link check"
    fi

    # Row 13: the off-screen test's refusal, by its functions; nothing set; checked once, before the device.
    ce=$(grep -c 'check_environment();' "$m")
    cel=$(at 'check_environment();' "$out/setup.c")
    if ! grep -Eq 'SetEnvironmentVariable|putenv' "$m" "$w" "$out/core.c" &&
       grep -q 'GetEnvironmentStringsW' "$m" && grep -q 'GetEnvironmentVariableW(' "$m" &&
       grep -q 'otest_env_entry_refused(' "$m" && grep -q 'otest_env_exact' "$m" &&
       ! grep -Eq '"(VK_|MESA_|AGX_|ASAHI_|DXVK_|HONEYKRISP)' "$m" "$w" "$out/core.c" &&
       [ "$ce" -eq 1 ] && [ -n "$cel" ] && [ -n "$cd_" ] && [ "$cel" -lt "$cd_" ]; then
        ok 13 "the shared refusal (no prefix list of our own); nothing set; check_environment() once, before the device"
    else
        bad 13 "environment: a write, a missing lookup, a prefix list of our own, or check_environment() calls $ce / order"
    fi

    # Row 14: the image name is the agreement's constant, checked by the shared rule.
    if grep -q 'otest_base_name_is(.*AGXW_AGREE_GEARS_IMAGE)' "$m" &&
       [ "$(cat "$m" "$w" "$out/core.c" | grep -c 'aurora-gears-test\.exe')" -eq 0 ] &&
       [ "$(grep -c '"aurora-gears-test\.exe"' "$here/gears_core.h")" -eq 1 ]; then
        ok 14 "AGXW_AGREE_GEARS_IMAGE checked with otest_base_name_is; the string written once, in gears_core.h"
    else
        bad 14 "the image name check or its one definition"
    fi

    # Row 15: mode 1 shows nothing; user32 only in window.c.
    if ! grep -Eq 'CreateWindow|SwapChain|Present|MessageBox|user32' "$m" && grep -q 'L"user32.dll"' "$w" &&
       grep -q -- '-mconsole' "$here/build.sh" 2>/dev/null && ! grep -Eq 'luser32|lgdi32|ld3d11|ldxgi' "$here/build.sh" 2>/dev/null; then
        ok 15 "main.c: no window, swap chain or present; user32.dll only in window.c; build.sh -mconsole, no such import library"
    else
        bad 15 "main.c names a window/swap chain/present/user32, window.c does not load user32.dll, or build.sh"
    fi

    # Row 16: never returns from wmain, never exits.
    if [ ! -s "$out/wmain.c" ]; then
        bad 16 "wmain() not found"
    elif grep -Eq '(^|[^_[:alnum:]])return([^_[:alnum:]]|$)' "$out/wmain.c"; then
        bad 16 "wmain() has a return"
    elif grep -Eq '(^|[^_[:alnum:]])(_?exit|_Exit|quick_exit|abort)[[:space:]]*\(' "$m" "$w"; then
        bad 16 "main.c or window.c calls exit, _exit, _Exit, quick_exit or abort"
    else
        ok 16 "wmain() never returns; no exit family"
    fi

    # Row 17: the marker's one definition.
    nm=$(grep -c '__attribute__((used)) static const char k_marker\[\] = AGXW_PACKAGE_VERSION_MARKER;' "$m")
    nl=$(cat "$m" "$w" | grep -c 'AGXW_PACKAGE_VERSION_MARKER')
    if [ "$nm" -eq 1 ] && [ "$nl" -eq 1 ]; then
        ok 17 "k_marker defined once; the macro used nowhere else"
    else
        bad 17 "k_marker definitions $nm, macro uses $nl"
    fi

    # Rows 18, 52: the window modes are reached only from their two starts, and refuse before anything is shown.
    body window_checks "$w" > "$out/checks.c"
    body gears_run_window "$w" > "$out/run_window.c"
    rf=$(at 'gears_window_refusal_first(' "$out/checks.c")
    u32=$(at 'gears_win_load(L"user32.dll")' "$out/checks.c")
    rr=$(at 'gears_window_refusal(&f)' "$out/checks.c")
    wc_=$(at 'window_checks(mode);' "$out/run_window.c")
    ch=$(at 'gears_win_chain(' "$out/run_window.c")
    rc=$(at 'RegisterClassExW' "$out/run_window.c")
    cw=$(at 'CreateWindowExW' "$out/run_window.c")
    calls=$(grep -c 'gears_run_window(' "$m")
    guard=$(grep -B1 'gears_run_window(a.mode)' "$out/wmain.c" | grep -c 'a.mode == GEARS_MODE_WINDOW || a.mode == GEARS_MODE_GDI')
    if [ -n "$rf" ] && [ -n "$u32" ] && [ -n "$rr" ] && [ "$rf" -lt "$u32" ] && [ "$u32" -lt "$rr" ] &&
       [ -n "$wc_" ] && [ -n "$ch" ] && [ -n "$rc" ] && [ -n "$cw" ] &&
       [ "$wc_" -lt "$ch" ] && [ "$ch" -lt "$rc" ] && [ "$rc" -lt "$cw" ] && [ "$calls" -eq 1 ] && [ "$guard" -eq 1 ]; then
        ok 18 "window modes: first-stage refusal before user32 is loaded, the rest before the chain and the window; reached only from their starts"
    else
        bad 18 "window order (first ${rf:-?} < user32 ${u32:-?} < refusal ${rr:-?}; checks ${wc_:-?} < chain ${ch:-?} < class ${rc:-?} < window ${cw:-?}) or the one guarded call ($calls, $guard)"
    fi

    # Row 19: nothing reaches beyond the process.
    banned='CreateProcess|ShellExecute|WinExec|(^|[^_[:alnum:]])system[[:space:]]*\(|WTS[A-Z]|SetThreadDesktop|SwitchDesktop|OpenInputDesktop|OpenProcessToken|DuplicateToken|Impersonate|SetThreadToken|OpenProcess|ReadProcessMemory|WriteProcessMemory|SendInput|keybd_event|mouse_event|SetThreadExecutionState|PowerCreateRequest|PowerSetRequest|(^|[^_[:alnum:]])Reg(Open|Create|Set|Get|Query|Delete|Enum|Close|Load|Save|Replace|Restore|Flush|Notify|Connect|Copy|Rename)[A-Za-z]*[[:space:]]*\(|HONEYKRISP|DestroyWindow'
    hits=$(cat "$m" "$w" "$out/core.c" | grep -Ec "$banned")
    if [ "$hits" -eq 0 ]; then
        ok 19 "no launch, session, desktop, token, process, input, wake, registry, HONEYKRISP or DestroyWindow name in the three files"
    else
        bad 19 "$hits line(s) name a banned API"
    fi

    # Row 20: mode 2's stall watchdog and its end without teardown.
    body gears_win_end "$m" > "$out/win_end.c"
    if grep -q 'CreateThread(' "$w" && grep -q 'GEARS_WINDOW_STALL_MS' "$w" && grep -q 'gears_win_end(GEARS_END_QUIT' "$w" &&
       grep -q 'TerminateProcess(GetCurrentProcess()' "$out/win_end.c" && grep -q 'gears_window_outcome(' "$out/win_end.c" &&
       grep -q 'GEARS_WINDOW_HOLD_MS' "$m"; then
        ok 20 "window modes: a stall watchdog (10 s); quit ends at once through gears_win_end(); every end by gears_window_outcome(); failures held up to 60 s"
    else
        bad 20 "window.c stall watchdog, the quit path, gears_win_end()'s TerminateProcess or mapping, or main.c's hold"
    fi

    # Row 25: the input layout's names, formats and offsets are the signature's.
    if grep -q '{gears_sem_position, 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 0,' "$m" &&
       grep -q '{gears_sem_normal, 0, DXGI_FORMAT_R32G32B32_FLOAT, 0, 12,' "$m"; then
        ok 25 "input layout: POSITION and NORMAL, R32G32B32_FLOAT, offsets 0 and 12, the core's names"
    else
        bad 25 "the input layout does not match the vertex shader's signature"
    fi

    # Row 27: a refused shader goes to the one helper.
    body shader_fail "$m" > "$out/shader_fail.c"
    if grep -q 'gears_shader_rejected(' "$out/shader_fail.c" &&
       [ "$(grep -E 'CreateVertexShader|CreatePixelShader|CreateInputLayout' "$m" | grep -c '(dev,\|(c->dev,')" -eq 3 ] &&
       [ "$(grep -c 'shader_fail(GEARS_CALL_' "$m")" -ge 3 ]; then
        ok 27 "CreateVertexShader, CreatePixelShader and CreateInputLayout refusals go to shader_fail()"
    else
        bad 27 "the three shader calls or their refusal helper"
    fi

    # Row 32: the core has no math.h.
    if grep -q '#include <math.h>' "$core"; then
        bad 32 "gears_core.c includes math.h"
    else
        ok 32 "gears_core.c: its own sin, cos, atan2 and sqrt"
    fi

    # Row 48: an image is named only after its rename.
    if grep -A1 'write_file(.*_img' "$m" | grep -q 'have_last_image = 1\|have_bad_image = 1'; then
        ok 48 "the image lines are set only when write_file() (tmp, then rename) succeeded"
    else
        bad 48 "an image line is not tied to its write_file()"
    fi

    # Row 49: records are published by an atomic count after they are complete.
    body publish_record "$m" > "$out/publish.c"
    cp_=$(at 'g_recs[' "$out/publish.c")
    st=$(at 'atomic_store(&g_recs_done' "$out/publish.c")
    if [ -n "$cp_" ] && [ -n "$st" ] && [ "$cp_" -lt "$st" ] && grep -q 'atomic_load(&g_recs_done)' "$m"; then
        ok 49 "a record is written, then its count is stored; the writers load the count"
    else
        bad 49 "publish_record(): the record before atomic_store(&g_recs_done), or the load"
    fi

    # Row 54: the window loops wait for messages until the frame is due.
    body pace "$w" > "$out/pace.c"
    if grep -q 'gears_pace(' "$out/pace.c" && grep -q 'MsgWaitForMultipleObjects(' "$out/pace.c" &&
       grep -q 'QS_ALLINPUT' "$out/pace.c" && [ "$(grep -c 'pace(&next_due)' "$w")" -eq 2 ]; then
        ok 54 "both window loops pace through gears_pace(), answering messages while they wait"
    else
        bad 54 "pace(): gears_pace, MsgWaitForMultipleObjects(QS_ALLINPUT), or a loop not using it"
    fi

    # Row 56: mode 3's read-back ends 10 s after its frame.
    body gears_win_frame_dib "$m" > "$out/frame_dib.c"
    if grep -q 'GEARS_GDI_FRAME_WAIT_MS' "$out/frame_dib.c" && grep -q 'frame_through(' "$out/frame_dib.c" &&
       grep -q 'gears_dib_convert(' "$out/frame_dib.c"; then
        ok 56 "mode 3: frame_through() with a 10 s deadline, then gears_dib_convert()"
    else
        bad 56 "gears_win_frame_dib(): the deadline, frame_through() or the conversion"
    fi

    # Row 57: private resources only: no misc flags, no swap chain in mode 3's path.
    body run_gdi "$w" > "$out/run_gdi.c"
    body make_target "$m" > "$out/target.c"
    if ! grep -Eq 'MiscFlags|RESOURCE_MISC|GDI_COMPATIBLE|KEYEDMUTEX|SHARED' "$m" "$w" &&
       ! grep -Eq 'SwapChain|Present|IDXGI|GetDC\(\)|IDXGISurface' "$out/run_gdi.c" &&
       grep -q 'D3D11_USAGE_STAGING' "$out/target.c" && grep -q 'gears_win_target(' "$out/run_gdi.c"; then
        ok 57 "mode 3: the target, depth and staging of make_target(), no misc flag anywhere, no swap chain or DXGI in run_gdi()"
    else
        bad 57 "a misc flag, a shared/GDI-compatible name, or DXGI in mode 3's path"
    fi

    # Row 58: no blit to a minimized window.
    ic=$(at 'IsIconic(' "$out/run_gdi.c")
    sd=$(at 'StretchDIBits(' "$out/run_gdi.c")
    if [ -n "$ic" ] && [ -n "$sd" ] && [ "$ic" -lt "$sd" ] && grep -q 'gears_win_end(GEARS_END_BLIT' "$out/run_gdi.c"; then
        ok 58 "IsIconic() before StretchDIBits(); a failed blit ends through gears_win_end(GEARS_END_BLIT)"
    else
        bad 58 "the minimized-window guard or the blit's end"
    fi

    # Row 61: d3dcompiler_47.dll optional System32 load and D3DCompile lookup (absent falls back, wrong path fails 50).
    body load_system "$m" > "$out/load_sys.c"
    if grep -q 'L"d3dcompiler_47.dll"' "$out/load_sys.c" && grep -q '"D3DCompile"' "$out/load_sys.c" &&
       grep -q 'GEARS_COMPILER_DLL_ABSENT' "$out/load_sys.c" &&
       grep -q 'GEARS_COMPILER_MISSING_EXPORT' "$out/load_sys.c"; then
        ok 61 "load_system() loads d3dcompiler_47.dll optionally by System32 path and resolves D3DCompile"
    else
        bad 61 "load_system(): d3dcompiler_47.dll optional load, D3DCompile lookup, or compiler status"
    fi

    # Row 62: build_shaders() compiles embedded HLSL first, routes through gears_shader_choose(), formats shader-finding.
    body build_shaders "$m" > "$out/build_sh.c"
    body try_compile "$m" > "$out/try_comp.c"
    if grep -q 'g_compile(' "$out/try_comp.c" && grep -q 'gears_hlsl' "$out/try_comp.c" &&
       grep -q 'gears_hlsl_vs_entry' "$out/build_sh.c" && grep -q 'gears_hlsl_ps_entry' "$out/build_sh.c" &&
       [ "$(grep -c 'gears_shader_choose(' "$out/build_sh.c")" -eq 2 ] &&
       grep -q 'gears_shader_finding_format(' "$out/build_sh.c"; then
        ok 62 "build_shaders(): compiles gears_hlsl first, decides both shaders with gears_shader_choose(), formats shader-finding"
    else
        bad 62 "build_shaders() / try_compile(): D3DCompile on gears_hlsl, two gears_shader_choose() calls, or finding format"
    fi

    # Rows 63-65: no fallback on layout mismatch or device refusal; shader_fail() passes chosen form; fill_common() carries form and finding.
    body create_shared "$m" > "$out/create_sh.c"
    body fill_common "$m" > "$out/fill_c.c"
    if grep -q 'GEARS_CHOOSE_LAYOUT_ERROR' "$out/build_sh.c" && grep -q 'GEARS_CHOOSE_BOTH_FAILED' "$out/build_sh.c" &&
       ! grep -Eq 'gears_dxbc_vs|gears_dxbc_ps|g_compile' "$out/create_sh.c" &&
       grep -q 'g_vs_form' "$out/shader_fail.c" && grep -q 'g_ps_form' "$out/shader_fail.c" &&
       grep -q 'r->vs_form' "$out/fill_c.c" && grep -q 'r->ps_form' "$out/fill_c.c" &&
       grep -q 'r->shader_finding' "$out/fill_c.c"; then
        ok 63 "no fallback on layout error or device refusal; shader_fail() passes form; fill_common() carries forms and shader-finding"
    else
        bad 63 "layout/both-failed handling, create_shared() fallback guard, shader_fail() form, or fill_common() shader fields"
    fi

    # README: the rules for the sheet's author and the user, and the new shader order.
    rd=$here/README.md
    if [ -s "$rd" ] && grep -q '^- A missing result.txt is read as a crash' "$rd" &&
       grep -q '^- No sheet, script or program of ours ever starts mode 2 or mode 3' "$rd" &&
       grep -q '666c16e8' "$rd" && grep -q 'It cannot draw at the desk' "$rd" &&
       grep -q 'd3dcompiler_47.dll' "$rd" && grep -q 'shader-finding' "$rd" &&
       ! grep -q 'No d3dcompiler_47.dll is loaded' "$rd" &&
       ! grep -q 'The planned fallback' "$rd"; then
        ok 0 "README.md: missing result = crash; nothing of ours starts mode 2 or 3; the gate from 666c16e8; it cannot draw at the desk; compile-first shader route"
    else
        bad 0 "README.md missing or without its rules / updated shader route"
    fi
fi

flags="-std=c11 -Wall -Wextra -Werror"
srcs="$core $otest $here/gears_core_tests.c"
inc="-I$here -I$here/../offscreen-test"
compiler=/usr/bin/cc

# shellcheck disable=SC2086 # word splitting of the flag lists is intended
if "$compiler" $flags $inc $srcs -o "$out/gears" -lm; then
    "$out/gears" "$fxc" || failed=1
else
    echo "gears core: FAIL (does not build with $compiler)"
    failed=1
fi

echo "gears core: re-running under ASan/UBSan"
# shellcheck disable=SC2086
if "$compiler" $flags -fsanitize=address,undefined -fno-sanitize-recover=all \
       -fno-omit-frame-pointer -g $inc $srcs -o "$out/gears-san" -lm; then
    "$out/gears-san" "$fxc" || failed=1
else
    echo "gears core (sanitizers): FAIL (does not build with $compiler)"
    failed=1
fi

echo "source checks: $nsrc"
if [ "$failed" -ne 0 ]; then
    echo "gears test host run: FAIL"
    exit 1
fi
echo "gears test host run: OK"
