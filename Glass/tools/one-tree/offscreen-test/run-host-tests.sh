#!/bin/sh
# SPDX-License-Identifier: MIT
#
# The dry run of the off-screen test program, on this Mac: one check per row
# of FAILURE-MODES.md marked "host" or "source".
#
#   1. Source checks on main.c (the Windows part, which needs windows.h and
#      cannot run here) and otest_core.c: rows 1, 3, 5, 6, 7, 8, 9, 12, 13,
#      19, 20, 22 (the marker's one definition), 24 (the README). Comments are removed first, line
#      numbers kept.
#   2. otest_core_tests.c with otest_core.c, /usr/bin/cc -std=c11 -Wall
#      -Wextra -Werror: rows 1-4, 6-11, 13-18, 21.
#   3. The same under ASan/UBSan.
#
# Writes only under a fresh folder in $TMPDIR. Exit 0 only when all pass.

set -u

here=$(cd "$(dirname "$0")" && pwd)
main=$here/main.c
core=$here/otest_core.c

out=$(mktemp -d "${TMPDIR:-/tmp}/aurora-otest-tests.XXXXXX")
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

if [ ! -s "$main" ] || [ ! -s "$core" ]; then
    bad 0 "main.c or otest_core.c missing"
else
    strip "$main" > "$out/main.c"
    strip "$core" > "$out/core.c"
    m=$out/main.c

    # Row 1: the watchdog thread starts before the first DLL load; the process
    # ends by TerminateProcess, never ExitProcess.
    wd=$(grep -n 'CreateThread(' "$m" | head -1 | cut -d: -f1)
    wdline=$(grep 'CreateThread(' "$m" | head -1)
    ld=$(grep -n 'LoadLibraryExW(' "$m" | head -1 | cut -d: -f1)
    case $wdline in *watchdog*) wdok=1 ;; *) wdok=0 ;; esac
    if [ -n "$wd" ] && [ -n "$ld" ] && [ "$wdok" -eq 1 ]; then
        # the call that starts it (start_watchdog) must come before the call that loads
        startcall=$(grep -n 'start_watchdog(' "$m" | sed -n 2p | cut -d: -f1)
        loadcall=$(grep -n 'load_system(' "$m" | sed -n 2p | cut -d: -f1)
        if [ -n "$startcall" ] && [ -n "$loadcall" ] && [ "$startcall" -lt "$loadcall" ]; then
            ok 1 "start_watchdog() (line $startcall) runs before load_system() (line $loadcall)"
        else
            bad 1 "start_watchdog() call ${startcall:-?} not before load_system() call ${loadcall:-?}"
        fi
    else
        bad 1 "watchdog CreateThread or LoadLibraryExW not found"
    fi
    if grep -q 'TerminateProcess(GetCurrentProcess()' "$m" && ! grep -q 'ExitProcess' "$m"; then
        ok 1 "TerminateProcess on its own process; no ExitProcess"
    else
        bad 1 "TerminateProcess missing or ExitProcess present"
    fi

    # Row 3: tmp file renamed into place with REPLACE_EXISTING.
    mv_all=$(grep -c 'MoveFileExW(' "$m")
    mv_good=$(grep 'MoveFileExW(' "$m" | grep -c 'MOVEFILE_REPLACE_EXISTING')
    if [ "$mv_all" -ge 1 ] && [ "$mv_all" -eq "$mv_good" ] && grep -q 'L"\.tmp"' "$m" &&
       grep -q 'L"\.wd\.tmp"' "$m"; then
        ok 3 "$mv_all MoveFileExW call(s), all MOVEFILE_REPLACE_EXISTING; .tmp and .wd.tmp"
    else
        bad 3 "MoveFileExW calls $mv_all, with REPLACE_EXISTING $mv_good, or .tmp/.wd.tmp missing"
    fi

    # Row 5: the stale result is deleted at start.
    if grep -q 'DeleteFileW(g_out)' "$m" && grep -q 'DeleteFileW(g_tmp)' "$m"; then
        ok 5 "DeleteFileW of the final and the .tmp path"
    else
        bad 5 "DeleteFileW(g_out) / DeleteFileW(g_tmp) not found"
    fi

    # Row 6: crash handlers (the exception filter and SIGABRT, through one
    # installer) set before the arguments are read and again after the device
    # is made; the core allocates nothing and prints nothing.
    awk '/^install_crash_handlers\(/ { on = 1 } on { print } on && /^}$/ { exit }' "$m" > "$out/install.c"
    awk '/^wmain\(/ { on = 1 } on { print } on && /^}$/ { exit }' "$m" > "$out/wmain6.c"
    first_inst=$(grep -n 'install_crash_handlers()' "$out/wmain6.c" | sed -n 1p | cut -d: -f1)
    second_inst=$(grep -n 'install_crash_handlers()' "$out/wmain6.c" | sed -n 2p | cut -d: -f1)
    parse_at=$(grep -n 'otest_parse_args(' "$out/wmain6.c" | head -1 | cut -d: -f1)
    device_at=$(grep -n 'g_create_device(' "$out/wmain6.c" | head -1 | cut -d: -f1)
    if grep -q 'SetUnhandledExceptionFilter(on_crash)' "$out/install.c" &&
       grep -q 'signal(SIGABRT, on_abort)' "$out/install.c" &&
       [ -n "$first_inst" ] && [ -n "$second_inst" ] && [ -n "$parse_at" ] && [ -n "$device_at" ] &&
       [ "$first_inst" -lt "$parse_at" ] && [ "$second_inst" -gt "$device_at" ]; then
        ok 6 "filter and SIGABRT installed before the arguments (line $first_inst) and after the device (line $second_inst)"
    else
        bad 6 "crash handlers: installer or its two calls (before parse, after device) not found"
    fi
    if grep -Eq '(^|[^_[:alnum:]])(malloc|calloc|realloc|free|strdup|printf|sprintf|snprintf|vsnprintf|fprintf|puts|fputs)[[:space:]]*\(' \
           "$out/core.c"; then
        bad 6 "otest_core.c calls the heap or the printf family"
    else
        ok 6 "otest_core.c: no heap, no printf family"
    fi

    # Row 7: in the device section every FAILED() goes to fail_dev(), and
    # fail_dev() asks GetDeviceRemovedReason.
    b=$(grep -n 'OTEST-DEVICE-SECTION-BEGIN' "$main" | cut -d: -f1)
    e=$(grep -n 'OTEST-DEVICE-SECTION-END' "$main" | cut -d: -f1)
    if [ -n "$b" ] && [ -n "$e" ] && [ "$b" -lt "$e" ]; then
        sed -n "${b},${e}p" "$m" > "$out/section.c"
        nf=$(grep -c 'FAILED(' "$out/section.c")
        nd=$(grep 'FAILED(' "$out/section.c" | grep -c 'fail_dev(')
        if [ "$nf" -ge 8 ] && [ "$nf" -eq "$nd" ]; then
            ok 7 "device section: $nf FAILED() checks, all to fail_dev()"
        else
            bad 7 "device section: $nf FAILED() checks, $nd to fail_dev()"
        fi
    else
        bad 7 "device section markers not found"
    fi
    awk '/^fail_dev\(/ { on = 1 } on { print } on && /^}$/ { exit }' "$m" > "$out/fail_dev.c"
    if grep -q 'GetDeviceRemovedReason' "$out/fail_dev.c"; then
        ok 7 "fail_dev() calls GetDeviceRemovedReason"
    else
        bad 7 "fail_dev() does not call GetDeviceRemovedReason"
    fi

    # Row 8: every Map is DO_NOT_WAIT.
    maps=$(grep -c '_Map(' "$m")
    mapsdnw=$(grep '_Map(' "$m" | grep -c 'D3D11_MAP_FLAG_DO_NOT_WAIT')
    if [ "$maps" -ge 1 ] && [ "$maps" -eq "$mapsdnw" ]; then
        ok 8 "$maps Map call(s), all D3D11_MAP_FLAG_DO_NOT_WAIT"
    else
        bad 8 "Map calls $maps, with DO_NOT_WAIT $mapsdnw"
    fi

    # Row 9: the "flush issued" flag is set just before the Flush call, the
    # failure helper passes it, and the wait's end goes through the core.
    fl=$(grep -n 'g_flushed = 1;' "$m" | head -1 | cut -d: -f1)
    fc=$(grep -n 'ID3D11DeviceContext_Flush(' "$m" | head -1 | cut -d: -f1)
    nfl=$(grep -c 'g_flushed = 1;' "$m")
    if [ -n "$fl" ] && [ -n "$fc" ] && [ "$nfl" -eq 1 ] && [ $((fc - fl)) -eq 1 ] &&
       grep -q 'otest_classify_failure(.*g_flushed)' "$out/fail_dev.c" &&
       grep -q 'otest_wait_outcome(' "$m"; then
        ok 9 "g_flushed = 1 on the line before Flush; fail_dev() passes it; the wait ends through otest_wait_outcome()"
    else
        bad 9 "flush flag (line ${fl:-?}, Flush ${fc:-?}, $nfl sets) or its use in fail_dev()/the wait not found"
    fi

    # Row 12: System32 DLLs by full path only; module paths checked; the
    # process's DLL search order untouched.
    lw=$(grep -c 'LoadLibraryExW(' "$m")
    lws=$(grep 'LoadLibraryExW(' "$m" | grep -c 'LOAD_LIBRARY_SEARCH_SYSTEM32')
    if [ "$lw" -ge 1 ] && [ "$lw" -eq "$lws" ] &&
       ! grep -Eq 'LoadLibrary(A|W|ExA)?[[:space:]]*\(' "$m" &&
       ! grep -Eq 'SetDefaultDllDirectories|SetDllDirectory|AddDllDirectory' "$m" &&
       grep -q 'GetModuleFileNameW(' "$m"; then
        ok 12 "$lw LoadLibraryExW call(s), all LOAD_LIBRARY_SEARCH_SYSTEM32; module paths read; search order untouched"
    else
        bad 12 "LoadLibraryExW $lw / with SYSTEM32 $lws, or another load form, or a search-order change"
    fi

    # Row 13: the program sets nothing in its environment.
    if grep -Eq 'SetEnvironmentVariable|putenv' "$m"; then
        bad 13 "main.c writes the environment"
    else
        ok 13 "main.c sets no environment variable"
    fi
    if grep -q 'GetEnvironmentStringsW' "$m" && grep -q 'GetEnvironmentVariableW(' "$m"; then
        ok 13 "the whole block and Windows' own lookup are both asked"
    else
        bad 13 "GetEnvironmentStringsW or GetEnvironmentVariableW missing"
    fi
    # every refused name goes into the list; the one result comes after both passes
    awk '/^check_environment\(/ { on = 1 } on { print } on && /^}$/ { exit }' "$m" > "$out/env.c"
    addl=$(grep -n -A1 'if (otest_env_entry_refused(name))$' "$out/env.c" |
           grep -c 'otest_namelist_add(&g_env, name, otest_env_name_len(name));')
    nfin=$(grep -c 'finish(&r);' "$out/env.c")
    finl=$(grep -n 'finish(&r);' "$out/env.c" | tail -1 | cut -d: -f1)
    gevl=$(grep -n 'GetEnvironmentVariableW(' "$out/env.c" | tail -1 | cut -d: -f1)
    if [ "$addl" -eq 1 ] && [ "$nfin" -eq 1 ] && [ -n "$finl" ] && [ -n "$gevl" ] && [ "$finl" -gt "$gevl" ] &&
       ! grep -q 'fail(OTEST_SETUP_ERROR, OTEST_PHASE_ENV, "environment", NULL' "$out/env.c" &&
       grep -q 'r.env_names = g_env.text;' "$out/env.c"; then
        ok 13 "every refused name is added; one result, after both passes, with the whole list"
    else
        bad 13 "check_environment(): unconditional add $addl, results $nfin, result after the lookups ${finl:-?} > ${gevl:-?}"
    fi
    awk '/^wmain\(/ { on = 1 } on { print } on && /^}$/ { exit }' "$m" > "$out/wmain13.c"
    ce=$(grep -c 'check_environment()' "$out/wmain13.c")
    cel=$(grep -n 'check_environment()' "$out/wmain13.c" | head -1 | cut -d: -f1)
    cdl=$(grep -n 'g_create_device(' "$out/wmain13.c" | head -1 | cut -d: -f1)
    cea=$(grep -c 'check_environment()' "$m")
    if [ "$ce" -eq 1 ] && [ "$cea" -eq 1 ] && [ -n "$cel" ] && [ -n "$cdl" ] && [ "$cel" -lt "$cdl" ]; then
        ok 13 "check_environment() called once, before D3D11CreateDevice (the DLL's own variable is not seen)"
    else
        bad 13 "check_environment() calls: $ce in wmain, $cea in all; before the device: ${cel:-?} < ${cdl:-?}"
    fi

    # Row 19: no window, no swap chain, no present, graphics only.
    if grep -Eq 'CreateWindow|SwapChain|Present|MessageBox|CreateComputeShader|CSSetShader|Dispatch|UnorderedAccess|UNORDERED_ACCESS' "$m"; then
        bad 19 "main.c names a window, swap chain, present, compute or UAV"
    else
        ok 19 "no window, swap chain, present, compute or UAV in main.c"
    fi
    if grep -Eq 'luser32|lgdi32|ld3d11|ldxgi' "$here/build.sh" 2>/dev/null ||
       ! grep -q -- '-mconsole' "$here/build.sh" 2>/dev/null; then
        bad 19 "build.sh links user32/gdi32/d3d11/dxgi or lacks -mconsole"
    else
        ok 19 "build.sh: -mconsole, no user32/gdi32/d3d11/dxgi import library"
    fi

    # Row 20: never returns from wmain, never exit()s.
    awk '/^wmain\(/ { on = 1 } on { print } on && /^}$/ { exit }' "$m" > "$out/wmain.c"
    if [ ! -s "$out/wmain.c" ]; then
        bad 20 "wmain() not found"
    elif grep -Eq '(^|[^_[:alnum:]])return([^_[:alnum:]]|$)' "$out/wmain.c"; then
        bad 20 "wmain() has a return"
    elif grep -Eq '(^|[^_[:alnum:]])(_?exit|_Exit|quick_exit|abort)[[:space:]]*\(' "$m"; then
        bad 20 "main.c calls exit, _exit, _Exit, quick_exit or abort"
    else
        ok 20 "wmain() never returns; no exit family"
    fi

    # Row 24: the README holds the sheet author's three rules.
    rd=$here/README.md
    if [ -s "$rd" ] &&
       grep -q '^- A missing result file is read as a crash, never as "not run"\.$' "$rd" &&
       grep -q '^- The sheet records the exit code and the result file' "$rd" &&
       grep -q '^- Boot 1 is judged PASS only on code 20 with one of the four reasons (removed, hung, reset, driver-internal error)' "$rd"; then
        ok 24 "README.md: missing file = crash; record code and file; boot 1 PASS only on 20 with one of four reasons"
    else
        bad 24 "README.md missing or without the three rules"
    fi

    # Row 22: the marker's one definition.
    nm=$(grep -c '__attribute__((used)) static const char k_marker\[\] = AGXW_PACKAGE_VERSION_MARKER;' "$m")
    nl=$(grep -c 'AGXW_PACKAGE_VERSION_MARKER' "$m")
    if [ "$nm" -eq 1 ] && [ "$nl" -eq 1 ]; then
        ok 22 "k_marker defined once; the macro used nowhere else"
    else
        bad 22 "k_marker definitions $nm, macro uses $nl"
    fi
fi

flags="-std=c11 -Wall -Wextra -Werror"
srcs="$core $here/otest_core_tests.c"
compiler=/usr/bin/cc

# shellcheck disable=SC2086 # word splitting of the flag list is intended
if "$compiler" $flags -I"$here" $srcs -o "$out/otest" -lpthread; then
    "$out/otest" || failed=1
else
    echo "otest core: FAIL (does not build with $compiler)"
    failed=1
fi

echo "otest core: re-running under ASan/UBSan"
# shellcheck disable=SC2086
if "$compiler" $flags -fsanitize=address,undefined -fno-sanitize-recover=all \
       -fno-omit-frame-pointer -g -I"$here" $srcs -o "$out/otest-san" -lpthread; then
    "$out/otest-san" || failed=1
else
    echo "otest core (sanitizers): FAIL (does not build with $compiler)"
    failed=1
fi

echo "source checks: $nsrc"
if [ "$failed" -ne 0 ]; then
    echo "off-screen test host run: FAIL"
    exit 1
fi
echo "off-screen test host run: OK"
