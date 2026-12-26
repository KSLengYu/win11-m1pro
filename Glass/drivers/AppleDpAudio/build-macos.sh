#!/bin/zsh
# SPDX-License-Identifier: MIT
# Cross-build AppleDpAudio.sys (KMDF + ACX) and dpaudio_ctl.exe for ARM64 Windows.
set -euo pipefail

driver=${0:A:h}
project_dir=${driver:h:h}
asahi_root=${AURORA_ASAHI_WORKSPACE:?set AURORA_ASAHI_WORKSPACE}
wdk=${WDK_ROOT:-$asahi_root/build/deps/wdk-arm64-26100.6584/package/c}
sdk=${SDK_ROOT:-$asahi_root/build/deps/windows-sdk-cpp-26100.6584/package/c}
compiler=${CLANG_CL:-/opt/homebrew/opt/llvm/bin/clang-cl}
linker=${LINKER:-/opt/homebrew/bin/lld-link}
readobj=${LLVM_READOBJ:-/opt/homebrew/opt/llvm/bin/llvm-readobj}
dlltool=${LLVM_DLLTOOL:-/opt/homebrew/opt/llvm/bin/llvm-dlltool}
out=${OUT_DIR:-$project_dir/build/apple-dp-audio}
shim=$out/wdk-clang-include
wdk_include=$wdk/Include/10.0.26100.0
sdk_include=$sdk/Include/10.0.26100.0
wdf_include=$wdk/Include/wdf/kmdf/1.33
acx_include=$wdk_include/km/acx/km/1.1
wdf_lib=$wdk/Lib/wdf/kmdf/ARM64/1.33
wdk_lib=$wdk/Lib/10.0.26100.0/km/ARM64
acx_lib=$wdk_lib/acx/km/1.1

for required in "$compiler" "$linker" "$readobj" \
    "$wdf_lib/wdfdriverentry.lib" "$acx_lib/acxstub.lib" "$acx_include/acx.h"; do
    [[ -e $required ]] || { print -u2 "missing dependency: $required"; exit 2; }
done

mkdir -p "$out" "$shim"
cp "$wdk_include/km/wdm.h" "$shim/wdm.h"
sed -i '' 's/\&##_variable/\&_variable/' "$shim/wdm.h"

typeset -a includes flags sources objects
includes=(
    /I "$shim" /I "$wdf_include" /I "$acx_include"
    /I "$wdk_include/km/crt" /I "$wdk_include/km" /I "$wdk_include/shared"
    /I "$sdk_include/shared" /I "$sdk_include/ucrt"
    /I "$driver" /I "$project_dir/common/adt"
    /I "$project_dir/drivers/AppleSio"
    /I "$project_dir/drivers/AppleDart"
    /I "$project_dir/drivers/AppleRtkit"
    /I "$project_dir/drivers/AppleDisplayExt"
    /I "$project_dir/drivers/AppleMcaAudio"
)
flags=(
    --target=aarch64-pc-windows-msvc /nologo /c /O2 /Z7 /W3 /kernel /GS-
    /guard:cf /Zl /clang:-mgeneral-regs-only
    /clang:-Wno-unknown-pragmas
    /clang:-Wno-ignored-attributes /clang:-Wno-nonportable-include-path
    /clang:-Wno-ignored-pragma-intrinsic /clang:-Wno-pragma-pack
    /clang:-Wno-microsoft-enum-forward-reference /clang:-Wno-visibility
    /clang:-Wno-deprecated-declarations /clang:-Wno-microsoft-anon-tag
    /clang:-Wno-static-in-inline /clang:-Wno-unused-function
    /D_ARM64_ /DARM64 /D_WIN64 /D_KERNEL_MODE /DPOOL_NX_OPTIN=1
    /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33
    /DACX_VERSION_MAJOR=1 /DACX_VERSION_MINOR=1
    /DNTDDI_VERSION=0x0A000010 /D_WIN32_WINNT=0x0A00
)
sources=(
    "$driver/AppleDpAudioCore.c"
    "$driver/AppleDpAudioSio.c"
    "$driver/AppleDpAudioAcx.c"
    "$driver/AppleDpAudio.c"
    "$project_dir/drivers/AppleSio/AppleSioCore.c"
    "$project_dir/drivers/AppleDart/AppleDartCore.c"
    "$project_dir/drivers/AppleRtkit/AppleAscCore.c"
    "$project_dir/drivers/AppleRtkit/AppleRtkitCore.c"
    "$project_dir/drivers/AppleRtkit/AppleRtkitRuntimeCore.c"
)
objects=()
for source in $sources; do
    object=$out/${source:t:r}.obj
    "$compiler" $flags $includes "/Fo$object" -- "$source"
    objects+=("$object")
done

"$linker" /nologo /driver /machine:arm64 /subsystem:native,10.0 /osversion:10.0 \
    /stack:0x40000 /guard:cf /nodefaultlib /tsaware:no /integritycheck \
    /merge:memcmp_=.text /merge:memcpy_=.text /merge:memmove_=.text \
    /merge:memset_=.text /merge:strlen_=.text \
    /merge:_guard_check_icall_=.rdata /merge:_guard_dispatch_icall_=.rdata \
    /section:.text,ERP /section:.rdata,RP /section:.data,RWP /section:.pdata,RP \
    /entry:FxDriverEntry /debug \
    "/out:$out/AppleDpAudio.sys" $objects \
    "$acx_lib/acxstub.lib" \
    "$wdf_lib/wdfdriverentry.lib" "$wdf_lib/wdfldr.lib" \
    "$wdk_lib/ntoskrnl.lib" "$wdk_lib/hal.lib" "$wdk_lib/libcntpr.lib" \
    "$wdk_lib/ksguid.lib" "$wdk_lib/bufferoverflowfastfailk.lib"

sed 's/\$ARCH\$/arm64/g' "$driver/AppleDpAudio.inx" > "$out/AppleDpAudio.inf"
headers=$("$readobj" --file-headers --coff-imports "$out/AppleDpAudio.sys")
[[ $headers == *IMAGE_FILE_MACHINE_ARM64* &&
   $headers == *"Name: WDFLDR.SYS"* ]] || {
    print -u2 "AppleDpAudio architecture or KMDF import is invalid"
    exit 3
}

# Build dpaudio_ctl.exe (zero CRT deps)
"$compiler" --target=aarch64-pc-windows-msvc /nologo /c /O2 /GS- /Zl /W3 \
    /clang:-fno-builtin \
    /D_ARM64_ /DARM64 /D_WIN64 /D_WIN32_WINNT=0x0A00 \
    -imsvc "$sdk_include/um" -imsvc "$sdk_include/shared" -imsvc "$wdk_include/km/crt" \
    /I "$driver" \
    "/Fo$out/dpaudio_ctl.obj" -- "$driver/dpaudio_ctl.c"

cat > "$out/ctl_kernel32.def" <<'DEF'
LIBRARY kernel32.dll
EXPORTS
CreateFileA
DeviceIoControl
CloseHandle
GetLastError
GetStdHandle
WriteFile
GetCommandLineA
ExitProcess
DEF
cat > "$out/ctl_user32.def" <<'DEF'
LIBRARY user32.dll
EXPORTS
wvsprintfA
DEF
cat > "$out/ctl_ntdll.def" <<'DEF'
LIBRARY ntdll.dll
EXPORTS
strcmp
atoi
DEF
for mod in kernel32 user32 ntdll; do
    "$dlltool" -m arm64 -d "$out/ctl_${mod}.def" -l "$out/ctl_${mod}.lib"
done

"$linker" /nologo /machine:ARM64 /subsystem:console /osversion:10.0 /nodefaultlib \
    /entry:mainCRTStartup /timestamp:0 /dynamicbase /nxcompat \
    "/out:$out/dpaudio_ctl.exe" "$out/dpaudio_ctl.obj" \
    "$out/ctl_kernel32.lib" "$out/ctl_user32.lib" "$out/ctl_ntdll.lib"
