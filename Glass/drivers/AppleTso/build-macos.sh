#!/bin/zsh
# SPDX-License-Identifier: MIT
# Cross-build and test-sign AppleTso.sys (ARM64 Windows kernel driver for Apple Silicon hardware TSO).
set -euo pipefail

driver=${0:A:h}
project_dir=${driver:h:h}
asahi_root=${AURORA_ASAHI_WORKSPACE:?set AURORA_ASAHI_WORKSPACE to the toolchain workspace}
wdk=${WDK_ROOT:-$asahi_root/build/deps/wdk-arm64-26100.6584/package/c}
sdk=${SDK_ROOT:-$asahi_root/build/deps/windows-sdk-cpp-26100.6584/package/c}
certs=${CERTS_ROOT:-$wdk/tools/certificates}
compiler=${CLANG_CL:-/opt/homebrew/opt/llvm/bin/clang-cl}
linker=${LINKER:-$(command -v lld-link || echo /opt/homebrew/opt/lld/bin/lld-link)}
readobj=${LLVM_READOBJ:-/opt/homebrew/opt/llvm/bin/llvm-readobj}
out=${OUT_DIR:-$project_dir/build/apple-tso}
shim=$out/wdk-clang-include
wdk_include=$wdk/Include/10.0.26100.0
sdk_include=$sdk/Include/10.0.26100.0
wdk_lib=$wdk/Lib/10.0.26100.0/km/ARM64

for required in "$compiler" "$linker" "$readobj" "$wdk_lib/ntoskrnl.lib" "$wdk_lib/wdmsec.lib"; do
    [[ -e $required ]] || { print -u2 "missing dependency: $required"; exit 2; }
done

mkdir -p "$out" "$shim"
cp "$wdk_include/km/wdm.h" "$shim/wdm.h"
sed -i '' 's/\&##_variable/\&_variable/' "$shim/wdm.h"

typeset -a includes flags
includes=(
    /I "$shim"
    /I "$wdk_include/km/crt"
    /I "$wdk_include/km"
    /I "$wdk_include/shared"
    /I "$sdk_include/shared"
    /I "$sdk_include/ucrt"
    /I "$driver"
    /I "$project_dir/include"
)
flags=(
    --target=aarch64-pc-windows-msvc /nologo /c /O2 /Z7 /W4 /WX /kernel /GS-
    /guard:cf /Zl /clang:-mgeneral-regs-only
    /clang:-Wno-unknown-pragmas
    /clang:-Wno-ignored-attributes
    /clang:-Wno-nonportable-include-path
    /clang:-Wno-ignored-pragma-intrinsic
    /clang:-Wno-pragma-pack
    /clang:-Wno-microsoft-enum-forward-reference
    /clang:-Wno-visibility
    /clang:-Wno-deprecated-declarations
    /clang:-Wno-microsoft-anon-tag
    /clang:-Wno-unused-but-set-variable
    /clang:-Wno-switch
    /clang:-Wno-extra-tokens
    /clang:-Wno-static-in-inline
    /clang:-Wno-microsoft-include
    /D_ARM64_ /DARM64 /D_WIN64 /D_KERNEL_MODE /DPOOL_NX_OPTIN=1
    /DNTDDI_VERSION=0x0A000010 /D_WIN32_WINNT=0x0A00
)

"$compiler" $flags $includes "/Fo$out/AppleTso.obj" -- "$driver/AppleTso.c"

"$linker" /driver /machine:arm64 /subsystem:native,10.0 /osversion:10.0 \
    /stack:0x40000 /guard:cf /nodefaultlib /tsaware:no /integritycheck \
    /merge:memcmp_=.text /merge:memcpy_=.text /merge:memmove_=.text \
    /merge:memset_=.text /section:.text,ERP /section:.rdata,RP \
    /section:.data,RWP /section:.pdata,RP /entry:DriverEntry \
    /debug:full /timestamp:0 "/out:$out/AppleTso.unsigned.sys" \
    "/pdb:$out/AppleTso.pdb" "$out/AppleTso.obj" \
    "$wdk_lib/ntoskrnl.lib" "$wdk_lib/hal.lib" "$wdk_lib/wdmsec.lib" \
    "$wdk_lib/libcntpr.lib" "$wdk_lib/bufferoverflowfastfailk.lib"

rm -f "$out/AppleTso.sys"
if [[ -f "$certs/OEM_Test_Cert_2017.pfx" ]] && command -v osslsigncode >/dev/null 2>&1; then
    osslsigncode sign \
        -pkcs12 "$certs/OEM_Test_Cert_2017.pfx" \
        -pass "" \
        -ac "$certs/OEM_Intermediate_Cert_2017.cer" \
        -h sha256 \
        -n "Aurora AppleTso Driver" \
        -in "$out/AppleTso.unsigned.sys" \
        -out "$out/AppleTso.sys"
    rm -f "$out/AppleTso.unsigned.sys"
else
    mv "$out/AppleTso.unsigned.sys" "$out/AppleTso.sys"
fi

"$readobj" --file-headers "$out/AppleTso.sys" | grep -E "Machine:|Characteristics"
shasum -a 256 "$out/AppleTso.sys"
print "Built and signed: $out/AppleTso.sys"
