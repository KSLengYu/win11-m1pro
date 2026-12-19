#!/bin/bash
# SPDX-License-Identifier: MIT
# GPU desktop session on J804: the RAM-route desktop (the image is uploaded into the carrier's RAM
# store, about 17 min for 13 GiB) under a scanout carrier with --windows-scanout on, the matching Mu FD,
# the GPU in mode g2 (grants fw-mmio,boot-control), the internal keyboard and trackpad, host tick on
# CPU 7. The image comes from gpu-desktop-image.py (g18wddm on ACPI\AGHN0001).
# THIS SCRIPT DRIVES J804: it restarts it into the proxy, uploads, brings the MTP up, spends the
# boot's GPU firmware session at POWER and ends with P_REBOOT (the only way out while the MTP runs).
# Nothing is written to the internal SSD: no NVMe backend, no partition, no NVRAM.
#
# usage: m6-gpu-desktop-session.sh <image name> [--minutes N] [--kbd-only] [--no-wait-linux] [--gates-only]
#   <image name>  $M6_GPU_IMAGES/<name>.img, checked against <name>.sha256
#   --minutes N   how long after guest entry the session runs (default 22); touch $OUT/STOP to end early
# Stop rules: $OUT/STOP; run_guest exits; a carrier GPU refusal/denial/fault; an SError or launcher error;
# the time. Then: Ctrl-C, the teardown, the shadow (fbdump) and the panel surface (scandump), P_REBOOT,
# Linux back. Files: $M6_RUN_ROOT/gpu/gpu-desktop/.
#
# Configuration (environment; see ../README.md):
#   J804_PRIVATE_DATA, M6_RUN_ROOT, M6_AURA_DIR, M6_SESSION_DIR, J804_HOST, M6_TP_FW, M6_GUEST_RAM,
#   M6_PYTHON as for m6-input-session.sh
#   M6_CARRIER, M6_CARRIER_SHA256   the scanout carrier and its SHA-256 (built from M6_AURA_DIR)
#   M6_FD, M6_FD_SHA256             the scanout Mu FD and its SHA-256
#   M6_GPU_IMAGES                   image directory (gpu-desktop-image.py output)
#   M6_CAPS, M6_CAPS2               the carrier's expected capability words (defaults: the scanout carrier)
#   M6_GPU_STORE                       --windows-ahci-store-size (default 13312M)
#   M6_GPU_POOL_MIB                    --windows-gpu-pool-mib (unset: the carrier's default pool)
#   M6_OWNER_DAY_OK=1, M6_OWNER_DAY_NOTE   lift a guest-SError day rule on the owner's word
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
TOOLS=$(cd "$HERE/.." && pwd)
PY=${M6_PYTHON:-python3}
NAME=${1:-}; shift || true
[ -n "$NAME" ] || { sed -n '2,/^set -u$/p' "$0" | sed '$d'; exit 2; }
MIN=22; KBDONLY=0; WAITLINUX=1; GATESONLY=0
while [ $# -gt 0 ]; do
  case "$1" in
    --minutes) MIN=${2:-}; shift 2;;
    --kbd-only) KBDONLY=1; shift;;
    --no-wait-linux) WAITLINUX=0; shift;;
    --gates-only) GATESONLY=1; shift;;
    *) echo "unknown option $1"; exit 2;;
  esac
done
need() { [ -n "${!1:-}" ] || { echo "REFUSED: set $1 ($2)"; exit 1; }; }
need J804_PRIVATE_DATA "per-machine data root the carrier's launcher reads"
need M6_AURA_DIR "aura worktree at the carrier's commit"
need M6_CARRIER "scanout carrier binary"; need M6_CARRIER_SHA256 "the carrier binary's SHA-256"
need M6_FD "scanout Mu FD"; need M6_FD_SHA256 "the FD's SHA-256"
need M6_SESSION_DIR "J804 proxy session tools (session.sh, leave2.sh)"
need M6_GPU_IMAGES "image directory (gpu-desktop-image.py output)"
export J804_PRIVATE_DATA
ROOT="${M6_RUN_ROOT:-$J804_PRIVATE_DATA}"
G="$M6_GPU_IMAGES"
OUT="$ROOT/gpu/gpu-desktop"
FBDUMP="$TOOLS/fbdump.py"
SCANDUMP="$TOOLS/scandump.py"
READER="$TOOLS/serial-reader.py"
TPFW="${M6_TP_FW:-}"
CAR=$M6_CARRIER
CARSHA=$M6_CARRIER_SHA256
W=$M6_AURA_DIR
AWREV=$(git -C "$W" rev-parse --short=8 HEAD 2>/dev/null || echo unknown)
CAPS2=${M6_CAPS2:-0x41574932000000ff}
FD=$M6_FD
FDSHA=$M6_FD_SHA256
GUESTRAM=${M6_GUEST_RAM:-0x1013c000000:0x1059d600000}
GUESTTOP=${GUESTRAM%%:*}
STORE=${M6_GPU_STORE:-13312M}
POOLARGS=(); [ -n "${M6_GPU_POOL_MIB:-}" ] && POOLARGS=(--windows-gpu-pool-mib "$M6_GPU_POOL_MIB")
CAPS=${M6_CAPS:-0x4157494e0001ffdf}
CAREV='HV: GPU: (GFX1? TX 0x[0-9a-f]+ .*refused|CPU_CONTROL write .* refused|read of .* faulted|boot-control write faulted|UAT outlier|probe .*: (denied|refused|fault|locked|blocked))'

# ---- host-side gates
FREE=$(df -g / | awk 'NR==2 {print $4}')
[ "${FREE:-0}" -ge 10 ] || { echo "REFUSED: ${FREE:-?} GiB free on / (need >= 10)"; exit 1; }
[ "$(shasum -a 256 "$CAR" | cut -d' ' -f1)" = "$CARSHA" ] || { echo "BAD CARRIER HASH ($CAR)"; exit 1; }
[ "$(shasum -a 256 "$FD" | cut -d' ' -f1)" = "$FDSHA" ] || { echo "BAD FD HASH ($FD)"; exit 1; }
[ "$AWREV" != unknown ] || { echo "REFUSED: $W is not a git worktree"; exit 1; }
[ -z "$(git -C "$W" status --porcelain --untracked-files=no -- proxyclient src)" ] || { echo "REFUSED: $W has local changes"; exit 1; }
[ -f "$G/$NAME.img" ] && [ -f "$G/$NAME.sha256" ] || { echo "NO IMAGE $G/$NAME.img (gpu-desktop-image.py build)"; exit 1; }
IMGSHA=$(shasum -a 256 "$G/$NAME.img" | cut -d' ' -f1)
grep -q "^$IMGSHA  $NAME.img$" "$G/$NAME.sha256" || { echo "REFUSED: $NAME.img does not match $NAME.sha256"; exit 1; }
if [ "$KBDONLY" = 0 ]; then
  [ -n "$TPFW" ] && [ -f "$TPFW" ] || { echo "REFUSED: no trackpad firmware (set M6_TP_FW, or --kbd-only)"; exit 1; }
  if git -C "$(dirname "$TPFW")" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    echo "REFUSED: M6_TP_FW points into a git repository ($TPFW): Apple data stays out of repositories"; exit 1; fi
fi
for f in "$FBDUMP" "$READER" "$SCANDUMP"; do [ -f "$f" ] || { echo "NO $f"; exit 1; }; done
pgrep -f "^[^ ]*python[^ ]* .*proxyclient/tools/run_guest\.py|^(/bin/)?(ba)?sh [^ ]*m6-g[0-9a-z]*-session\.sh" | grep -vw $$ | grep -q . &&
  { echo "REFUSED: another run_guest or session script is running"; pgrep -fl "run_guest\.py|-session\.sh" | grep -vw $$; exit 1; }
SRC="host+kbd+tp"; [ "$KBDONLY" = 1 ] && SRC="host+kbd"
RGARGS=(-r -E 0
    --windows-guest-ram "$GUESTRAM"
    --windows-gic-cpuif software
    --windows-guest-compatibility t8152-pmu-undef
    --windows-ahci-image "$G/$NAME.img" --windows-ahci-store-size "$STORE"
    --windows-ahci-boot disk --windows-ahci-backend ram
    --windows-usb off
    --windows-gpu g2 --windows-gpu-g2-grant fw-mmio,boot-control
    ${POOLARGS[@]+"${POOLARGS[@]}"}
    --windows-scanout on
    --windows-input "$SRC" --windows-input-fn-default media --windows-input-require-mtp
    --windows-tick-cpu 7)
[ "$KBDONLY" = 0 ] && RGARGS+=(--windows-input-tp-fw "$TPFW")
# The SError day rule (dayrule.py, kind gpu-desk): an EL2 SError today refuses (never lifted).
# M6_OWNER_DAY_OK=1 passes --owner-day-ok (lifts a guest SError only) for a day the owner lifted in chat;
# M6_OWNER_DAY_NOTE names the file recording that decision (printed, and kept in the summary).
DROK=(); DRNOTE=""
if [ "${M6_OWNER_DAY_OK:-0}" = 1 ]; then
  DROK=(--owner-day-ok)
  DRNOTE="day rule: --owner-day-ok on the owner's word for $(date +%Y%m%d) (${M6_OWNER_DAY_NOTE:-no decision file named})"
  [ -n "${M6_OWNER_DAY_NOTE:-}" ] && [ -f "$M6_OWNER_DAY_NOTE" ] && DRNOTE="$DRNOTE: $(grep "$(date +%Y-%m-%d)" "$M6_OWNER_DAY_NOTE" | tail -1 | cut -c1-160)"
  echo "note: $DRNOTE"
fi
DR=$($PY -I "$TOOLS/dayrule.py" check --root "$ROOT" --kind gpu-desk ${DROK[@]+"${DROK[@]}"} 2>&1)
[ $? = 0 ] || { echo "$DR" | grep "^note: "; echo "$DR" | tail -1; exit 1; }
if [ "$GATESONLY" = 1 ]; then echo "GATES PASS: $NAME $IMGSHA carrier aura-$AWREV FD ${FDSHA:0:8} scanout on, $MIN min"; exit 0; fi

HOST=${J804_HOST:-$(sed -n 's/^J804_HOST=//p' "$J804_PRIVATE_DATA/local.env" 2>/dev/null | tr -d '"' | head -1)}
[ -n "$HOST" ] || { echo "REFUSED: set J804_HOST (J804's Linux address)"; exit 1; }
PS="$M6_SESSION_DIR"
wait_linux() { for _ in $(seq 1 60); do nc -z -G 3 "$HOST" 22 >/dev/null 2>&1 && return 0; sleep 5; done; return 1; }
carrier_reboot() {
  $PY - "$1" "$W/proxyclient" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
from aura.proxy import UartInterface, AuraProxy
try:
    iface = UartInterface(sys.argv[1]); p = AuraProxy(iface)
    iface.dev.timeout = 0.5
    while iface.dev.read(65536): pass
    iface.dev.timeout = 5
    iface.nop(); p.nop()
    p.reboot(); print("reboot sent (P_REBOOT)")
except Exception as e:
    print("reboot send:", type(e).__name__, e)
PYEOF
}
caffeinate -dims & CAFF=$!
trap 'kill $CAFF 2>/dev/null' EXIT

# ---- prep (enter through iBoot, chainload in place, gate, 12 CPUs, reader)
mkdir -p "$OUT"; rm -f "$OUT/.ts" "$OUT/.dev" "$OUT/.reader.pid" "$OUT/STOP"
TS=$(date +%Y%m%d-%H%M%S); echo "$TS" > "$OUT/.ts"
PF="$OUT/prep-$TS.out"
prep() {
  ( cd "$PS" && sh session.sh enter ) > "$OUT/enter-$TS.log" 2>&1 || { echo "ENTER FAILED"; tail -5 "$OUT/enter-$TS.log"; return 1; }
  AURADEVICE=$(cat "$PS/logs/current-device") $PY "$W/proxyclient/tools/chainload.py" --raw --vector-only "$CAR" \
    > "$OUT/chainload-$TS.log" 2>&1 || { echo "CHAINLOAD FAILED"; tail -3 "$OUT/chainload-$TS.log"; return 1; }
  sleep 3; for _ in $(seq 1 30); do ls /dev/cu.usbmodem*1 >/dev/null 2>&1 && break; sleep 1; done; sleep 2
  D=$(ls /dev/cu.usbmodem*1 | head -1); echo "$D" > "$OUT/.dev"
  $PY - "$D" "$W/proxyclient" "$CAPS" "$CAPS2" "$GUESTTOP" > "$OUT/gate-$TS.log" 2>&1 <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
from aura.proxy import UartInterface, AuraProxy, ProxyRemoteError, UartError
from aura.proxyutils import ProxyUtils
from aura import windows as w
want_caps, want_caps2, guest_top = int(sys.argv[3], 16), int(sys.argv[4], 16), int(sys.argv[5], 16)
iface = UartInterface(sys.argv[1]); p = AuraProxy(iface); u = ProxyUtils(p)
lo, hi = u.mrs((3, 0, 11, 3, 0)), u.mrs((3, 0, 11, 3, 1))
caps = p.hv_windows_capabilities()
caps2 = p.hv_windows_capabilities2()
print(f"GATE aura base 0x{u.base:x}, CTXR_D [0x{lo:x}, 0x{hi:x}], caps 0x{caps:x}, caps2 0x{caps2:x}")
if not lo <= u.base < hi or caps != want_caps or hi > guest_top: sys.exit("GATE FAIL")
if caps2 != want_caps2: sys.exit(f"GATE FAIL: CAPS2 is not 0x{want_caps2:x} (the scanout carrier)")
src = p.hv_windows_input(w.INPUT_OP_QUERY, w.INPUT_Q["sources"])
if src != 7: sys.exit(f"GATE FAIL: QUERY Q_SOURCES {src:#x}, not 7")
running, detail = w.t8152_mtp_running(p.read32)
print(f"GATE MTP: {detail}")
if running: sys.exit("GATE FAIL: the MTP is already running (RUN set): reboot through iBoot first")
t = p.hv_windows_tick_cpu(-1)
if t != 0: sys.exit(f"GATE FAIL: P_HV_WINDOWS_TICK_CPU(-1) returned {t}")
print("GATE PASS")
try: p.smp_start_secondaries()
except ProxyRemoteError: sys.exit("start FAILED")
except UartError: sys.exit("proxy stopped answering during the start")
dead = [c for c in range(12) if not p.smp_is_alive(c)]
print("live CPUs:", 12 - len(dead), "not live:", dead)
if dead: sys.exit("not all 12 live")
PYEOF
  rc=$?; grep -aE "aura 1\.0|GATE|live CPUs|FAIL" "$OUT/gate-$TS.log" | head; [ $rc = 0 ] || return 1
  G3=$(ls /dev/cu.usbmodem*3 | head -1)
  nohup $PY "$READER" "$G3" "$OUT/guest-serial-$TS.bin" > "$OUT/reader-$TS.err" 2>&1 &
  echo $! > "$OUT/.reader.pid"; echo "PREP OK ts=$TS dev=$D reader=$(cat "$OUT/.reader.pid")"
}
prep 2>&1 | tee "$PF"
if [ "${PIPESTATUS[0]}" != 0 ]; then
  echo "PREP FAILED (log $PF)"
  if grep -q "ENTER FAILED" "$PF"; then echo "  session.sh enter failed: sh \"$PS/session.sh\" status; no hard reset"; exit 1; fi
  if [ -f "$OUT/.dev" ]; then carrier_reboot "$(cat "$OUT/.dev")" 2>&1 | tee -a "$PF"
  else sh "$PS/leave2.sh" 2>&1 | tee -a "$PF"; fi
  wait_linux && echo "  J804 Linux is back" || echo "  J804 Linux not back after 5 min (check network, session.sh status)"
  exit 1
fi
DEV=$(cat "$OUT/.dev"); SER="$OUT/guest-serial-$TS.bin"; RGO="$OUT/run_guest-$TS.out"; SUM="$OUT/session-$TS.txt"
say() { echo "$*"; echo "$*" >> "$SUM"; }
say "GPU desktop ts=$TS image $NAME $IMGSHA carrier aura-$AWREV FD ${FDSHA:0:8} scanout on minutes $MIN dev $DEV"
[ -n "$DRNOTE" ] && say "$DRNOTE"
say "launch: run_guest.py ${RGARGS[*]} -l $OUT/run-$TS.log $FD"
cp "$G/MANIFEST-$NAME.txt" "$OUT/manifest-$TS.txt" 2>/dev/null

PYTHONUNBUFFERED=1 AURADEVICE="$DEV" $PY "$W/proxyclient/tools/run_guest.py" "${RGARGS[@]}" \
    -l "$OUT/run-$TS.log" "$FD" > "$RGO" 2>&1 < /dev/null &
RG=$!
say "run_guest pid $RG (launch $(date '+%H:%M:%S'))"

# ---- watch
T0=$(date +%s); TE=0; WHY=""
while :; do
  sleep 5; NOW=$(date +%s)
  if [ "$TE" = 0 ] && LC_ALL=C grep -aq "HV: Entering guest at 0x" "$RGO"; then TE=$NOW; say "$(date '+%H:%M:%S') guest entry (+$((NOW - T0)) s)"; fi
  [ -f "$OUT/STOP" ] && { WHY="STOP file"; break; }
  kill -0 $RG 2>/dev/null || { WHY="run_guest exited"; break; }
  if LC_ALL=C grep -aEq "$CAREV" "$RGO"; then WHY="carrier GPU event: $(LC_ALL=C grep -aE "$CAREV" "$RGO" | head -1 | cut -c1-200)"; break; fi
  if LC_ALL=C grep -aqE "T8152 launch refused|Traceback|SError|fatal report|Unhandled exception" "$RGO"; then
    WHY="launcher/carrier error: $(LC_ALL=C grep -aE "T8152 launch refused|Traceback|SError|fatal report|Unhandled exception" "$RGO" | head -1 | cut -c1-200)"; break; fi
  if [ "$TE" = 0 ] && [ $((NOW - T0)) -ge 2400 ]; then WHY="no guest entry within 2400 s"; break; fi
  if [ "$TE" != 0 ] && [ $((NOW - TE)) -ge $((MIN * 60)) ]; then WHY="time: $MIN min after entry"; break; fi
done
say "watch ended: $WHY"
rm -f "$OUT/STOP"
if LC_ALL=C grep -aq "SError" "$RGO"; then
  for _ in $(seq 1 45); do kill -0 $RG 2>/dev/null || break; sleep 2; done
fi
if kill -0 $RG 2>/dev/null; then
  kill -INT $RG; say "Ctrl-C sent to run_guest"
  for _ in $(seq 1 75); do
    LC_ALL=C grep -aq "The aura proxy stays up" "$RGO" && break
    kill -0 $RG 2>/dev/null || break
    sleep 2
  done
  for _ in $(seq 1 15); do kill -0 $RG 2>/dev/null || break; sleep 2; done
  kill -0 $RG 2>/dev/null && { say "run_guest still running after teardown: SIGTERM"; kill -TERM $RG; sleep 3; }
fi
sleep 3
LC_ALL=C grep -aE "G18WDDM: (g18wddm|Dxgk|StartDevice|POST|scanout|stats|resource|ControlInterrupt|CommitVidPn|PresentDisplayOnly|SetVidPnSource|QueryAdapterInfo: DRIVERCAPS|pool|exec|BUGCHECK|DbgPrint)" "$SER" 2>/dev/null |
  tr -d '\r' | cut -c1-400 | tail -30 | while read -r l; do say "serial: $l"; done
LC_ALL=C grep -aE "G18TOOL: |G18WIN: (k2: (heartbeat|hist|GO_LIVE|STOP)|live:)|G18W[A-Z]*: .*(fail|FAIL|fault|lost)|DBG\(" "$SER" 2>/dev/null |
  tr -d '\r' | cut -c1-400 | tail -150 | while read -r l; do say "serial: $l"; done
LC_ALL=C grep -aE "scanout|HV: T8152: input|MTP up|T8152 GPU: (powered|admitted)|HV: GPU: (access map|UAT audit at teardown|session ended)|Hypervisor refused|launch refused|The aura proxy stays up|Guest exit status|SError" "$RGO" |
  grep -v "site emulated" | tr -d '\r' | cut -c1-300 | tail -40 | while read -r l; do say "carrier: $l"; done

# ---- the shadow, the panel surface, P_REBOOT
$PY "$SCANDUMP" "$DEV" "$RGO" "$OUT/panel-$TS.png" "$W/proxyclient" 2>&1 | tee "$OUT/scandump-$TS.out"
[ -f "$OUT/panel-$TS.png" ] && say "panel surface (A2R10G10B10 scanout read back): $OUT/panel-$TS.png"
$PY "$FBDUMP" "$DEV" "$RGO" "$OUT/screen-$TS.png" "$W/proxyclient" reboot 2>&1 | tee "$OUT/fbdump-$TS.out"
LC_ALL=C grep -q "reboot sent" "$OUT/fbdump-$TS.out" || carrier_reboot "$DEV" 2>&1 | tee -a "$OUT/fbdump-$TS.out"
LC_ALL=C grep -q "reboot sent" "$OUT/fbdump-$TS.out" && say "P_REBOOT sent" || say "P_REBOOT NOT confirmed; no hard reset"
[ -f "$OUT/screen-$TS.png" ] && say "shadow: $OUT/screen-$TS.png"
if [ "$WAITLINUX" = 1 ]; then
  wait_linux && say "J804 Linux is back (ssh port open)" || say "J804 Linux not back after 5 min: network/Bonjour, then session.sh status; no hard reset"
fi
[ -f "$OUT/.reader.pid" ] && kill "$(cat "$OUT/.reader.pid")" 2>/dev/null && say "reader stopped"
echo "summary: $SUM"
