#!/bin/zsh
# SPDX-License-Identifier: MIT
# Cross-build AppleNvram.sys (KMDF 1.33, ARM64, strictly read-only Phase 3A) +
# AppleNvram.inf + AppleNvram.cdf + aurora-bless.exe (zero-CRT ARM64 CLI).
set -euo pipefail

driver=${0:A:h}
project_dir=${driver:h:h}
wdk=${WDK_ROOT:-${AURORA_ASAHI_WORKSPACE:?set WDK_ROOT/SDK_ROOT or AURORA_ASAHI_WORKSPACE}/build/deps/wdk-arm64-26100.6584/package/c}
sdk=${SDK_ROOT:-${AURORA_ASAHI_WORKSPACE:?set WDK_ROOT/SDK_ROOT or AURORA_ASAHI_WORKSPACE}/build/deps/windows-sdk-cpp-26100.6584/package/c}
compiler=${CLANG_CL:-/opt/homebrew/opt/llvm/bin/clang-cl}
linker=${LINKER:-$(command -v lld-link || echo /opt/homebrew/opt/lld/bin/lld-link)}
readobj=${LLVM_READOBJ:-/opt/homebrew/opt/llvm/bin/llvm-readobj}
dlltool=${LLVM_DLLTOOL:-/opt/homebrew/opt/llvm/bin/llvm-dlltool}
out=${OUT_DIR:-$project_dir/build/apple-nvram}
shim=$out/wdk-clang-include
wdk_include=$wdk/Include/10.0.26100.0
sdk_include=$sdk/Include/10.0.26100.0
wdf_include=$wdk/Include/wdf/kmdf/1.33
wdf_lib=$wdk/Lib/wdf/kmdf/ARM64/1.33
wdk_lib=$wdk/Lib/10.0.26100.0/km/ARM64

for required in "$compiler" "$linker" "$readobj" "$dlltool" \
    "$wdf_lib/wdfdriverentry.lib" "$wdk_lib/wdmsec.lib"; do
    [[ -e $required ]] || { print -u2 "missing dependency: $required"; exit 2; }
done

mkdir -p "$out" "$shim"
cp "$wdk_include/km/wdm.h" "$shim/wdm.h"
sed -i '' 's/\&##_variable/\&_variable/' "$shim/wdm.h"

# 1. Build AppleNvram.sys (KMDF 1.33, ARM64)
typeset -a includes flags sources objects
includes=(
    /I "$shim" /I "$wdf_include"
    /I "$wdk_include/km/crt" /I "$wdk_include/km" /I "$wdk_include/shared"
    /I "$sdk_include/shared" /I "$sdk_include/ucrt"
    /I "$driver" /I "$project_dir/common/adt"
)
flags=(
    --target=aarch64-pc-windows-msvc /nologo /c /O2 /Z7 /W4 /WX /kernel /GS-
    /guard:cf /Zl /clang:-mgeneral-regs-only
    /clang:-Wno-unknown-pragmas
    /clang:-Wno-ignored-attributes /clang:-Wno-nonportable-include-path
    /clang:-Wno-ignored-pragma-intrinsic /clang:-Wno-pragma-pack
    /clang:-Wno-microsoft-enum-forward-reference /clang:-Wno-visibility
    /clang:-Wno-deprecated-declarations /clang:-Wno-microsoft-anon-tag
    /clang:-Wno-unused-but-set-variable /clang:-Wno-switch
    /clang:-Wno-extra-tokens /clang:-Wno-static-in-inline
    /clang:-Wno-microsoft-include
    /D_ARM64_ /DARM64 /D_WIN64 /D_KERNEL_MODE /DPOOL_NX_OPTIN=1
    /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33
    /DNTDDI_VERSION=0x0A000010 /D_WIN32_WINNT=0x0A00
)

sources=(
    "$driver/AppleNvramAdtCore.c"
    "$driver/AppleNvramSpiNor.c"
    "$driver/AppleNvramFormat.c"
    "$driver/AppleNvram.c"
)
objects=()
for source in $sources; do
    object=$out/${source:t:r}.obj
    "$compiler" $flags $includes "/Fo$object" -- "$source"
    objects+=("$object")
done

"$linker" /driver /machine:arm64 /subsystem:native,10.0 /osversion:10.0 \
    /stack:0x40000 /guard:cf /nodefaultlib /tsaware:no /integritycheck \
    /merge:memcmp_=.text /merge:memcpy_=.text /merge:memmove_=.text \
    /merge:memset_=.text /section:.text,ERP /section:.rdata,RP \
    /section:.data,RWP /section:.pdata,RP /entry:FxDriverEntry \
    /debug:full /timestamp:0 "/out:$out/AppleNvram.sys" \
    "/pdb:$out/AppleNvram.pdb" $objects \
    "$wdf_lib/wdfdriverentry.lib" "$wdf_lib/wdfldr.lib" \
    "$wdk_lib/wdmsec.lib" "$wdk_lib/ntoskrnl.lib" "$wdk_lib/hal.lib" \
    "$wdk_lib/libcntpr.lib" "$wdk_lib/bufferoverflowfastfailk.lib"

sed 's/\$ARCH\$/arm64/g' "$driver/AppleNvram.inx" > "$out/AppleNvram.inf"
cp "$driver/AppleNvram.cdf" "$out/AppleNvram.cdf"

sys_headers=$("$readobj" --file-headers --coff-imports "$out/AppleNvram.sys")
[[ $sys_headers == *IMAGE_FILE_MACHINE_ARM64* &&
   $sys_headers == *"Name: WDFLDR.SYS"* ]] || {
    print -u2 "AppleNvram.sys architecture or KMDF import is invalid"
    exit 3
}

# 2. Build aurora-bless.exe (zero-CRT ARM64 CLI; kernel32.dll only)
typeset -a uflags usources uobjects
uflags=(
    --target=aarch64-pc-windows-msvc /nologo /c /O2 /GS- /Zl /W4 /WX
    /clang:-fno-builtin /clang:-mno-stack-arg-probe
    /clang:-Wno-unknown-pragmas /clang:-Wno-ignored-attributes
    /clang:-Wno-nonportable-include-path /clang:-Wno-pragma-pack
    /clang:-Wno-microsoft-enum-forward-reference /clang:-Wno-unused-function
    /D_ARM64_ /D_WIN64 /D_WIN32_WINNT=0x0A00
    -imsvc "$sdk_include/um" -imsvc "$sdk_include/shared" -imsvc "$wdk_include/km/crt"
    /I "$driver"
)
usources=(
    "$driver/AppleNvramFormat.c"
    "$driver/AppleNvramApfs.c"
    "$driver/cli/aurora-bless.c"
)
uobjects=()
for source in $usources; do
    object=$out/u_${source:t:r}.obj
    "$compiler" $uflags "/Fo$object" -- "$source"
    uobjects+=("$object")
done

cat > "$out/kernel32.def" <<'DEF'
LIBRARY kernel32.dll
EXPORTS
CloseHandle
CreateDirectoryW
CreateFileW
DeviceIoControl
ExitProcess
FlushFileBuffers
GetCommandLineW
GetCurrentProcess
GetFileAttributesW
GetLastError
GetProcAddress
GetProcessHeap
GetStdHandle
HeapAlloc
HeapFree
LoadLibraryW
LocalFree
ReadFile
SetFilePointerEx
WriteFile
DEF

"$dlltool" -m arm64 -d "$out/kernel32.def" -l "$out/kernel32.lib"

"$linker" /machine:arm64 /subsystem:console /osversion:10.0 /nodefaultlib /entry:mainCRTStartup \
    /timestamp:0 /dynamicbase /nxcompat "/out:$out/aurora-bless.exe" \
    $uobjects "$out/kernel32.lib"

exe_headers=$("$readobj" --file-headers --coff-imports "$out/aurora-bless.exe")
[[ $exe_headers == *IMAGE_FILE_MACHINE_ARM64* &&
   $exe_headers == *"Name: kernel32.dll"* ]] || {
    print -u2 "aurora-bless.exe architecture or kernel32 import is invalid"
    exit 4
}
import_count=$(print -r -- "$exe_headers" | grep -c "Name: " || true)
if (( import_count != 1 )); then
    print -u2 "aurora-bless.exe expected exactly 1 DLL import (kernel32.dll), got $import_count"
    print -r -- "$exe_headers" | grep "Name: " >&2
    exit 5
fi

print "Built cleanly:"
ls -lh "$out/AppleNvram.sys" "$out/AppleNvram.inf" "$out/AppleNvram.cdf" "$out/aurora-bless.exe"
shasum -a 256 "$out/AppleNvram.sys" "$out/aurora-bless.exe"
