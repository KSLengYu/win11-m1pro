#!/bin/sh
# SPDX-License-Identifier: MIT
# PE checks on m6input.sys: machine/subsystem, checksum, DLL characteristics,
# imports limited to ntoskrnl.exe + hidclass.sys and to the names listed in
# driver/def/*.def, .reloc present, no host paths, no SEH/CRT/GS imports.
# Optional: M6_NTOS_EXPORTS=<file with one ntoskrnl export name per line>
# (made locally from the 26100 media, never committed) re-checks every
# ntoskrnl import against the real export table.
set -eu
ROOT=$(cd "$(dirname "$0")/.." && pwd)
LLVM=${LLVM:-/opt/homebrew/opt/llvm/bin}
SYS=${1:-$ROOT/out/driver/m6input.sys}
fail=0
ro() { "$LLVM/llvm-readobj" "$@" "$SYS"; }
ok() { echo "ok   $*"; }
bad() { echo "FAIL $*"; fail=1; }

hdr=$(ro --file-headers)
echo "$hdr" | grep -q 'IMAGE_FILE_MACHINE_ARM64' && ok "machine ARM64" || bad "machine"
echo "$hdr" | grep -q 'IMAGE_SUBSYSTEM_NATIVE' && ok "subsystem NATIVE" || bad "subsystem"
python3 -I "$ROOT/tools/pe_checksum.py" "$SYS" >/dev/null && ok "PE checksum valid" || bad "PE checksum"
echo "$hdr" | grep -q 'TERMINAL_SERVER_AWARE' && bad "TERMINAL_SERVER_AWARE set" || ok "not TERMINAL_SERVER_AWARE"
echo "$hdr" | grep -q 'IMAGE_DLL_CHARACTERISTICS_DYNAMIC_BASE' && ok "DYNAMIC_BASE" || bad "DYNAMIC_BASE"
echo "$hdr" | grep -q 'IMAGE_DLL_CHARACTERISTICS_NX_COMPAT' && ok "NX_COMPAT" || bad "NX_COMPAT"
echo "$hdr" | grep -q 'BaseRelocationTableSize: 0x0$' && bad "no .reloc" || ok ".reloc present"
echo "$hdr" | grep -q 'LoadConfigTableSize: 0x0$' && echo "note no load config (/GS-, no CFG): fine under testsigning, WDK gap 5" || ok "load config present"

imports=$(ro --coff-imports)
dlls=$(echo "$imports" | awk '/Name:/{print $2}' | sort -u | tr '\n' ' ')
[ "$dlls" = "hidclass.sys ntoskrnl.exe " ] && ok "imports from: $dlls" || bad "unexpected import DLLs: $dlls"
syms=$(echo "$imports" | awk '/Symbol:/{print $2}')
listed=$(grep -h -E '^    [A-Za-z_]' "$ROOT"/driver/def/*.def | tr -d ' ')
for s in $syms; do
	echo "$listed" | grep -qx "$s" || bad "import $s is not in driver/def/*.def"
done
ok "$(echo "$syms" | wc -l | tr -d ' ') imports, all listed in driver/def"
for b in __CxxFrameHandler3 __C_specific_handler _fltused __security_check_cookie __security_cookie __chkstk; do
	echo "$syms" | grep -qx "$b" && bad "imports $b" || true
done
if [ -n "${M6_NTOS_EXPORTS:-}" ]; then
	for s in $(echo "$imports" | awk '/Name: ntoskrnl.exe/{f=1;next} /Name:/{f=0} f&&/Symbol:/{print $2}'); do
		grep -qx "$s" "$M6_NTOS_EXPORTS" || bad "ntoskrnl does not export $s"
	done
	ok "every ntoskrnl import is in $M6_NTOS_EXPORTS"
fi
secs=$(ro --sections | awk '/Name:/{print $2}' | tr '\n' ' ')
case "$secs" in *PAGE*|*INIT*) bad "pageable/discardable section in $secs (ISR/DPC paths must be resident)";; *) ok "sections: $secs";; esac
leak=$(strings "$SYS" | grep -F -e "$HOME" -e "$ROOT" -e "$(id -un)" || true)
[ -z "$leak" ] && ok "no host paths" || { bad "host paths in binary"; echo "$leak" | head -3; }
exit $fail
