#!/bin/bash
# SPDX-License-Identifier: MIT
# Keyboard and trackpad sessions on J804: the internal keyboard and trackpad, brought up by the
# carrier over the T8152 MTP, on the persistent Windows desktop route (the carrier's NVMe-backed AHCI
# disk on a named GPT partition, the no-USB Mu FD with the input device). The prep is the common one
# (the session tool's `enter`, chainload of the carrier in place, gate, 12 CPUs, vUART reader); then
# keep-awake, serial capture, fbdump and the clean exit through the carrier's P_REBOOT, only after
# "AHCI NVMe: ... CLEAN".
# THIS SCRIPT DRIVES J804: it restarts it into the proxy, brings the MTP up (the carrier switches the
# MTP's PMGR domains on, writes its own stream-4 DART entries, boots it; with the trackpad, two SMC
# pcIO writes for the AFE reset, nothing else on the SMC) and ends with P_REBOOT.
# Run it only when no other job is using J804 (no GPU or soak session).
#
# usage: m6-input-session.sh probe|desktop [--kbd-only] [--seconds N] [--minutes N] [--fn media|fkeys]
#                            [--tp-fw PATH] [--gates-only] [--no-wait-linux] [--owner-day-ok]
#   probe    step A, carrier only (no guest): the NVMe disk READ-ONLY (Windows is not started, nothing
#            is written), ATTACH brings the MTP up, then PROBE for --seconds (default 60, 10-120): the
#            carrier logs every keyboard/trackpad frame and its translation while the owner types and
#            touches; the launcher closes the disk (verdict), then P_REBOOT.
#   desktop  step B: the Windows-M6 desktop, read-write, with --windows-input host+kbd+tp (host+kbd
#            with --kbd-only) and --windows-input-require-mtp; the owner types in Notepad and moves the
#            pointer; the session ends after --minutes (default 20, 5-60) of guest time, when
#            $OUT/STOP exists (touch it to end early), or on a stop rule.
#   --kbd-only    keyboard only (no trackpad firmware, no SMC access)
#   --fn          the top row without Fn: media keys (default, as macOS) or F1-F12
#   --tp-fw PATH  the trackpad firmware container lifted from this machine's own macOS (default
#                 $M6_TP_FW; required unless --kbd-only); read at run time only, never copied
#   --gates-only  every host-side gate, "GATES PASS", stop before prep (nothing touches the M6)
#   --owner-day-ok lift the day rule for the desktop (dayrule.py, kind "desk": no further desktop
#                 boot on a day with a guest SError in a GPU session). An EL2 SError today in any
#                 session refuses both modes and is never lifted.
#
# Stop rules (desktop): an EL2 SError ("Unhandled exception" / "HV: fatal: SError at EL2": the carrier
# resets the M6 itself; no Ctrl-C, no fbdump, no further boot today); no guest entry within 900 s of
# the launch; the minutes after entry; $OUT/STOP; this Mac slept (clock jump > 30 s between 5 s ticks)
# or caffeinate is gone; run_guest exited (a refusal, e.g. --windows-input-require-mtp, or a guest
# reset/shutdown). Probe: run_guest exits by itself; it is stopped if it has not after 900 s + N.
# Then: Ctrl-C once (desktop), wait for run_guest's teardown, look for "AHCI NVMe: ... CLEAN":
#   CLEAN   fbdump.py ... reboot (the panel, then the carrier's P_REBOOT); probe: P_REBOOT only
#   not     NO reboot and NO hard reset: the proxy stays up; retry the disk close first
# then wait for J804's Linux, stop the reader, the host-side verdict. Files: $M6_RUN_ROOT/input/<mode>/.
#
# Configuration (environment; see README.md in this directory):
#   J804_PRIVATE_DATA   per-machine data root the carrier's launcher reads (partition config etc.)
#   M6_RUN_ROOT         where session records go and where the day rule reads (default $J804_PRIVATE_DATA)
#   M6_AURA_DIR         aura worktree at the carrier's commit (proxyclient/, src/)
#   M6_CARRIER, M6_CARRIER_SHA256   the carrier binary built from M6_AURA_DIR and its SHA-256
#   M6_FD, M6_FD_SHA256 the no-USB Mu FD with the input device and its SHA-256
#   M6_SESSION_DIR      the J804 proxy session tools (session.sh, leave2.sh, logs/current-device)
#   J804_HOST           J804's Linux address (default: J804_HOST= in $J804_PRIVATE_DATA/local.env)
#   M6_TP_FW            trackpad firmware path (see --tp-fw)
#   M6_WINDOWS_PARTITION GPT partition name of the Windows disk (default Windows-M6)
#   M6_GUEST_RAM        guest RAM window (default 0x1013c000000:0x1059d600000)
#   M6_PYTHON           Python with pyserial and PIL for the proxy tools (default python3)
set -u
HERE=$(cd "$(dirname "$0")" && pwd)
PY=${M6_PYTHON:-python3}
MODE=${1:-}; shift || true
case "$MODE" in
  probe|desktop) ;;
  *) sed -n '2,/^set -u$/p' "$0" | sed '$d'; exit 2;;
esac
KBDONLY=0; SECS=60; MIN=20; FN=media; TPFW="${M6_TP_FW:-}"; GATESONLY=0; WAITLINUX=1; DAYOK=0
while [ $# -gt 0 ]; do
  case "$1" in
    --kbd-only) KBDONLY=1; shift;;
    --seconds) SECS=${2:-}; shift 2;;
    --minutes) MIN=${2:-}; shift 2;;
    --fn) FN=${2:-}; shift 2;;
    --tp-fw) TPFW=${2:-}; shift 2;;
    --gates-only) GATESONLY=1; shift;;
    --no-wait-linux) WAITLINUX=0; shift;;
    --owner-day-ok) DAYOK=1; shift;;
    *) echo "unknown option $1"; exit 2;;
  esac
done
case "$SECS" in ''|*[!0-9]*) echo "REFUSED: --seconds takes whole seconds (10-120)"; exit 1;; esac
[ "$SECS" -ge 10 ] && [ "$SECS" -le 120 ] || { echo "REFUSED: --seconds $SECS outside 10-120"; exit 1; }
case "$MIN" in ''|*[!0-9]*) echo "REFUSED: --minutes takes whole minutes (5-60)"; exit 1;; esac
[ "$MIN" -ge 5 ] && [ "$MIN" -le 60 ] || { echo "REFUSED: --minutes $MIN outside 5-60"; exit 1; }
case "$FN" in media|fkeys) ;; *) echo "REFUSED: --fn media|fkeys"; exit 1;; esac

need() { [ -n "${!1:-}" ] || { echo "REFUSED: set $1 ($2)"; exit 1; }; }
need J804_PRIVATE_DATA "per-machine data root the carrier's launcher reads"
need M6_AURA_DIR "aura worktree at the carrier's commit"
need M6_CARRIER "carrier binary"; need M6_CARRIER_SHA256 "the carrier binary's SHA-256"
need M6_FD "no-USB Mu FD with the input device"; need M6_FD_SHA256 "the FD's SHA-256"
need M6_SESSION_DIR "J804 proxy session tools (session.sh, leave2.sh)"
export J804_PRIVATE_DATA
ROOT="${M6_RUN_ROOT:-$J804_PRIVATE_DATA}"
SRC="host+kbd+tp"; [ "$KBDONLY" = 1 ] && SRC="host+kbd"
ARM="$MODE-${SRC//+/-}"
OUT="$ROOT/input/$ARM"
CAR=$M6_CARRIER
CARSHA=$M6_CARRIER_SHA256
W=$M6_AURA_DIR                             # proxyclient at the carrier's commit
AWREV=$(git -C "$W" rev-parse --short=8 HEAD 2>/dev/null || echo unknown)
# The no-USB FD with INPUT (AHCI + vUART + INPUT + GPU flags, USB=FALSE).
FD=$M6_FD
FDSHA=$M6_FD_SHA256
GUESTRAM=${M6_GUEST_RAM:-0x1013c000000:0x1059d600000}   # the launcher carves the 8 MiB MTP area off its top
GUESTTOP=${GUESTRAM%%:*}
PART=${M6_WINDOWS_PARTITION:-Windows-M6}   # by GPT name, never by number
PARTENV="$J804_PRIVATE_DATA/d5/windows-partition.env"   # run_guest.py's default partition config
FBDUMP="$HERE/fbdump.py"
READER="$HERE/serial-reader.py"

# ---- host-side gates (nothing touches the M6 before prep)
FREE=$(df -g / | awk 'NR==2 {print $4}')
[ "${FREE:-0}" -ge 10 ] || { echo "REFUSED: this Mac has ${FREE:-?} GiB free on / (need >= 10)"; exit 1; }
[ -f "$CAR" ] || { echo "NO CARRIER $CAR"; exit 1; }
[ "$(shasum -a 256 "$CAR" | cut -d' ' -f1)" = "$CARSHA" ] || { echo "BAD CARRIER HASH ($CAR)"; exit 1; }
[ -f "$W/proxyclient/tools/run_guest.py" ] || { echo "NO PROXYCLIENT WORKTREE $W"; exit 1; }
[ "$AWREV" != unknown ] || { echo "REFUSED: $W is not a git worktree"; exit 1; }
[ -z "$(git -C "$W" status --porcelain --untracked-files=no -- proxyclient src)" ] ||
  { echo "REFUSED: $W has local changes in proxyclient/ or src/"; exit 1; }
grep -q "'--windows-input-probe-only'" "$W/proxyclient/tools/run_guest.py" ||
  { echo "REFUSED: run_guest in $W has no --windows-input-probe-only"; exit 1; }
[ -f "$FD" ] || { echo "NO FD $FD"; exit 1; }
FDGOT=$(shasum -a 256 "$FD" | cut -d' ' -f1)
[ "$FDGOT" = "$FDSHA" ] || { echo "REFUSED: $FD does not match M6_FD_SHA256: $FDGOT"; exit 1; }
[ -f "$PARTENV" ] || { echo "NO PARTITION CONFIG $PARTENV"; exit 1; }
for f in "$FBDUMP" "$READER"; do [ -f "$f" ] || { echo "NO $f"; exit 1; }; done
if [ "$KBDONLY" = 0 ]; then
  [ -n "$TPFW" ] && [ -f "$TPFW" ] || { echo "REFUSED: no trackpad firmware (${TPFW:-unset}): pass --tp-fw PATH or set"
    echo "  M6_TP_FW to the container lifted from this machine's own macOS (kept outside any repository), or run --kbd-only"; exit 1; }
  if git -C "$(dirname "$TPFW")" rev-parse --is-inside-work-tree >/dev/null 2>&1; then
    echo "REFUSED: --tp-fw points into a git repository ($TPFW): Apple data stays out of repositories"; exit 1; fi
fi
# The launch line (one place; checked below: no USB, partition by name, the input flags).
if [ "$MODE" = probe ]; then ACCESS=ro; else ACCESS=rw; fi
RGARGS=(-r -E 0
    --windows-guest-ram "$GUESTRAM"
    --windows-gic-cpuif software
    --windows-guest-compatibility t8152-pmu-undef
    --windows-ahci-backend nvme --windows-ahci-partition "$PART"
    --windows-ahci-nvme-access "$ACCESS" --windows-ahci-boot disk
    --windows-usb off --windows-gpu off
    --windows-input "$SRC" --windows-input-fn-default "$FN")
[ "$KBDONLY" = 0 ] && RGARGS+=(--windows-input-tp-fw "$TPFW")
if [ "$MODE" = probe ]; then RGARGS+=(--windows-input-probe "$SECS" --windows-input-probe-only)
else RGARGS+=(--windows-input-require-mtp); fi
for x in "${RGARGS[@]}"; do
  case "$x" in --windows-reset-on-exit|--windows-ahci-keep*|--windows-ahci-overwrite|drd1*|drd3*|admit|log|g2)
    echo "REFUSED: launch line has $x"; exit 1;; esac
done
# Another job on the M6: a run_guest or a session script on this Mac.
if pgrep -f "proxyclient/tools/run_guest.py" >/dev/null 2>&1 ||
   pgrep -f "m6-g[0-9]b?-session\.sh|m6-gpu-desktop-session\.sh|m6-serror-soak\.sh" >/dev/null 2>&1; then
  echo "REFUSED: another run_guest or session script is running on this Mac (another job is using the M6)"; exit 1
fi
LOCK="$ROOT/input/.lock"
mkdir -p "$ROOT/input"
if ! mkdir "$LOCK" 2>/dev/null; then
  echo "REFUSED: $LOCK exists (another input session, or a stale lock: remove it only if none runs)"; exit 1
fi
trap 'rmdir "$LOCK" 2>/dev/null' EXIT
# The day rule (dayrule.py): an EL2 SError today in any session ends M6 boots for the day (both
# modes, never lifted); the desktop is also refused on a day with a guest SError in a GPU session
# unless --owner-day-ok. The probe starts no guest.
if [ "$MODE" = probe ]; then DKIND=probe; else DKIND=desk; fi
DR=$($PY -I "$HERE/dayrule.py" check --root "$ROOT" --kind "$DKIND" \
      $([ "$DAYOK" = 1 ] && echo --owner-day-ok) 2>&1)
[ $? = 0 ] || { echo "$DR" | grep "^note: "; echo "$DR" | tail -1; exit 1; }
# This Mac: lid open, on AC (sleep freezes the guest: the 1 MiB CDC console ring fills).
if ioreg -r -k AppleClamshellState -d 4 2>/dev/null | grep -q '"AppleClamshellState" = Yes'; then
  echo "REFUSED: this Mac's lid is closed"; exit 1
fi
pmset -g batt 2>/dev/null | grep -q "AC Power" || echo "WARNING: this Mac is not on AC power"
if [ "$GATESONLY" = 1 ]; then
  echo "GATES PASS: $MODE $SRC (Fn $FN), carrier aura-$AWREV ${CARSHA:0:8}, FD ${FDSHA:0:8}, NVMe $PART $ACCESS$([ "$KBDONLY" = 0 ] && echo ", trackpad firmware $TPFW") (stopping before prep)"
  exit 0
fi

HOST=${J804_HOST:-$(sed -n 's/^J804_HOST=//p' "$J804_PRIVATE_DATA/local.env" 2>/dev/null | tr -d '"' | head -1)}
[ -n "$HOST" ] || { echo "REFUSED: set J804_HOST (J804's Linux address)"; exit 1; }
PS="$M6_SESSION_DIR"
wait_linux() { # up to 5 min for the M6's ssh port; 0 = up
  for _ in $(seq 1 60); do
    nc -z -G 3 "$HOST" 22 >/dev/null 2>&1 && return 0
    sleep 5
  done
  return 1
}
carrier_reboot() { # $1 = the carrier's proxy node: P_REBOOT on a fresh link (as fbdump.py reboot)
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
nvme_state() { # $1 = the carrier's proxy node: the NVMe disk's close state, read-only (3 CLEAN, 0 DETACHED)
  $PY - "$1" "$W/proxyclient" <<'PYEOF'
import sys
sys.path.insert(0, sys.argv[2])
from aura.proxy import UartInterface, AuraProxy
from aura import windows as w
try:
    iface = UartInterface(sys.argv[1]); p = AuraProxy(iface)
    iface.dev.timeout = 0.5
    while iface.dev.read(65536): pass
    iface.dev.timeout = 5
    iface.nop(); p.nop()
    st = p.hv_windows_ahci(w.AHCI_OP_NVME_STATUS, w.NVME_STATUS["state"])
    print(f"NVMe state {st} ({w.describe_nvme_state(st)}), wrote {p.hv_windows_ahci(w.AHCI_OP_NVME_STATUS, w.NVME_STATUS['wrote'])}")
except Exception as e:
    print("NVMe state read:", type(e).__name__, e)
PYEOF
}
not_back() { # Linux did not come back: what to check, in order (no hard reset first)
  echo "J804 Linux not reachable after 5 min. In order: (1) this Mac's network, the Thunderbolt bridge and"
  echo "  Bonjour (do not call J804 down before that); (2) sh \"$PS/session.sh\" status: if the proxy"
  echo "  answers, sh \"$PS/leave2.sh\" (watchdog restart; nothing is mounted while J804 is in the proxy);"
  echo "  (3) only if neither Linux nor the proxy answers and the last NVMe verdict was CLEAN:"
  echo "  sudo -n /usr/local/sbin/macvdmtool reboot."
}

# ---- this Mac stays awake for the whole session
caffeinate -dims & CAFF=$!
trap 'kill $CAFF 2>/dev/null; rmdir "$LOCK" 2>/dev/null' EXIT

# ---- step 1: prep (enter through iBoot so RUN is clear, chainload in place, gate, 12 CPUs, reader)
mkdir -p "$OUT"; rm -f "$OUT/.ts" "$OUT/.dev" "$OUT/.reader.pid" "$OUT/STOP"
TS=$(date +%Y%m%d-%H%M%S); echo "$TS" > "$OUT/.ts"
PF="$OUT/prep-$TS.out"
prep() {
  ( cd "$PS" && sh session.sh enter ) > "$OUT/enter-$TS.log" 2>&1 || { echo "ENTER FAILED"; tail -5 "$OUT/enter-$TS.log"; return 1; }
  # chainload.py (this branch) refuses by itself while the MTP runs (read-only check).
  AURADEVICE=$(cat "$PS/logs/current-device") $PY "$W/proxyclient/tools/chainload.py" --raw --vector-only "$CAR" \
    > "$OUT/chainload-$TS.log" 2>&1 || { echo "CHAINLOAD FAILED"; tail -3 "$OUT/chainload-$TS.log"; return 1; }
  sleep 3; for _ in $(seq 1 30); do ls /dev/cu.usbmodem*1 >/dev/null 2>&1 && break; sleep 1; done; sleep 2
  D=$(ls /dev/cu.usbmodem*1 | head -1); echo "$D" > "$OUT/.dev"
  $PY - "$D" "$W/proxyclient" "${M6_CAPS:-0x4157494e0001ffdf}" "${M6_CAPS2:-0x415749320000002f}" "$GUESTTOP" \
    > "$OUT/gate-$TS.log" 2>&1 <<'PYEOF'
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
if caps2 != want_caps2: sys.exit(f"GATE FAIL: CAPS2 is not 0x{want_caps2:x} (AHCI, USB, GPU, INPUT, NVMe)")
src = p.hv_windows_input(w.INPUT_OP_QUERY, w.INPUT_Q["sources"])
if src != 7: sys.exit(f"GATE FAIL: QUERY Q_SOURCES {src:#x}, not 7 (host, keyboard, trackpad): not the input carrier")
running, detail = w.t8152_mtp_running(p.read32)
print(f"GATE MTP: {detail}")
if running: sys.exit("GATE FAIL: the MTP is already running (RUN set): reboot through iBoot first")
print("GATE PASS")
try: p.smp_start_secondaries()
except ProxyRemoteError: sys.exit("start FAILED")
except UartError: sys.exit("proxy stopped answering during the start")
dead = [c for c in range(12) if not p.smp_is_alive(c)]
print("live CPUs:", 12 - len(dead), "not live:", dead)
if dead: sys.exit("not all 12 live")
PYEOF
  rc=$?; grep -aE "aura 1\.0|GATE|live CPUs|SMP: T8152 started|FAIL" "$OUT/gate-$TS.log" | head; [ $rc = 0 ] || return 1
  G3=$(ls /dev/cu.usbmodem*3 | head -1)
  nohup $PY "$READER" "$G3" "$OUT/guest-serial-$TS.bin" > "$OUT/reader-$TS.err" 2>&1 &
  echo $! > "$OUT/.reader.pid"; echo "PREP OK ts=$TS dev=$D reader=$(cat "$OUT/.reader.pid")"
}
prep 2>&1 | tee "$PF"
if [ "${PIPESTATUS[0]}" != 0 ]; then
  echo "PREP FAILED (log $PF): the MTP was not touched by this session"
  if [ ! -f "$OUT/enter-$TS.log" ] || grep -q "ENTER FAILED" "$PF"; then
    echo "  'session.sh enter' failed or did not run: the M6 is in Linux or in Stage 1's proxy. Run sh \"$PS/session.sh\" status,"
    echo "  then sh \"$PS/session.sh\" leave if it is in the proxy. No hard reset."; exit 1
  fi
  if [ -f "$OUT/.dev" ]; then
    echo "  the carrier is loaded (gate or CPU start failed): clean exit through its P_REBOOT on $(cat "$OUT/.dev")"
    carrier_reboot "$(cat "$OUT/.dev")" 2>&1 | tee -a "$PF"
  else
    echo "  the chainload failed or was refused: Stage 1's proxy (its P_REBOOT does nothing on J804): leave2.sh (watchdog restart)"
    sh "$PS/leave2.sh" 2>&1 | tee -a "$PF"
  fi
  if wait_linux; then echo "  J804 Linux is back (ssh port open)"; else not_back; fi
  exit 1
fi
DEV=$(cat "$OUT/.dev"); SER="$OUT/guest-serial-$TS.bin"; RGO="$OUT/run_guest-$TS.out"
SUM="$OUT/session-$TS.txt"
say() { echo "$*"; echo "$*" >> "$SUM"; }
say "INPUT $MODE ts=$TS sources $SRC Fn $FN carrier aura-$AWREV $CARSHA FD $FDSHA NVMe $PART $ACCESS dev $DEV"
say "launch: run_guest.py ${RGARGS[*]} -l $OUT/run-$TS.log $FD"
[ "$MODE" = probe ] && say "OWNER: when 'T8152 input PROBE: $SECS s from now' appears: type 'the quick brown fox 123', Fn+F1..F12, the arrows with and without Fn, Caps Lock$([ "$KBDONLY" = 0 ] && echo "; then one-finger move, tap, two-finger tap, click, two-finger click, two-finger scroll, a palm")"
[ "$MODE" = desktop ] && say "OWNER: at the desktop: Win+R, notepad, Enter; type a line; media keys; Fn+arrows$([ "$KBDONLY" = 0 ] && echo "; move the pointer, tap, click, two-finger scroll in Notepad"). touch $OUT/STOP to end early."

# ---- step 2: launch
PYTHONUNBUFFERED=1 AURADEVICE="$DEV" $PY "$W/proxyclient/tools/run_guest.py" "${RGARGS[@]}" \
    -l "$OUT/run-$TS.log" "$FD" > "$RGO" 2>&1 < /dev/null &
RG=$!
say "run_guest pid $RG (launch $(date '+%H:%M:%S'))"
tail -f "$RGO" 2>/dev/null & TAILP=$!

# ---- step 3: the watch (this Mac's clock); returns when a rule fires
START=$(date +%s); LAST=$START; ENTRY=""; KIND=""; WHY=""; NOTED_MTP=0; NEXT_PROGRESS=$((START + 60))
if [ "$MODE" = probe ]; then CAP=$((900 + SECS)); else CAP=0; fi
while :; do
  sleep 5
  NOW=$(date +%s)
  if [ $((NOW - LAST)) -gt 30 ]; then KIND=now; WHY="this Mac slept (the clock jumped $((NOW - LAST)) s)"; break; fi
  LAST=$NOW
  kill -0 $CAFF 2>/dev/null || { KIND=now; WHY="caffeinate is gone"; break; }
  if LC_ALL=C grep -aqE "Unhandled exception|HV: fatal: SError at EL2" "$RGO"; then
    KIND=el2; WHY="EL2 SError or exception (the carrier resets the M6 itself)"; break
  fi
  kill -0 $RG 2>/dev/null || { KIND=exited; WHY="run_guest exited"; break; }
  if [ "$NOTED_MTP" = 0 ] && LC_ALL=C grep -aq "HV: T8152: input: internal keyboard" "$RGO"; then
    NOTED_MTP=1
    LC_ALL=C grep -aE "HV: input: MTP (up|bring-up stopped)|HV: T8152: input: internal keyboard|T8152 input: live sources" "$RGO" |
      tr -d '\r' | cut -c1-300 | while read -r l; do say "$(date '+%H:%M:%S') carrier: $l"; done
  fi
  if [ "$MODE" = probe ]; then
    [ $((NOW - START)) -gt "$CAP" ] && { KIND=now; WHY="the probe launch did not end within $CAP s"; break; }
  elif [ -z "$ENTRY" ]; then
    if LC_ALL=C grep -aq "HV: Entering guest at" "$RGO"; then ENTRY=$NOW; say "$(date '+%H:%M:%S') guest entry"
    elif [ $((NOW - START)) -gt 900 ]; then KIND=now; WHY="no guest entry within 900 s of the launch"; break; fi
  else
    [ $((NOW - ENTRY)) -ge $((MIN * 60)) ] && { KIND="time"; WHY="$MIN min after entry"; break; }
    [ -f "$OUT/STOP" ] && { KIND=owner; WHY="$OUT/STOP"; rm -f "$OUT/STOP"; break; }
    if [ "$NOW" -ge "$NEXT_PROGRESS" ]; then
      NEXT_PROGRESS=$((NOW + 60))
      L=$(LC_ALL=C grep -a "HV: input: mtp kbd" "$RGO" | tail -1 | tr -d '\r' | cut -c1-300)
      [ -n "$L" ] && say "$(date '+%H:%M:%S') progress: $L"
    fi
  fi
done
say "watch ended ($KIND): $WHY"

# ---- step 4: stop the guest (not after an EL2 SError); wait for the teardown
if [ "$KIND" != el2 ] && kill -0 $RG 2>/dev/null; then
  kill -INT $RG; say "Ctrl-C sent to run_guest"
  for _ in $(seq 1 75); do kill -0 $RG 2>/dev/null || break; sleep 2; done
  kill -0 $RG 2>/dev/null && { say "run_guest still running 150 s after Ctrl-C: SIGTERM"; kill -TERM $RG; sleep 3; }
fi
sleep 3
kill $TAILP 2>/dev/null
# What the host can verify itself: the carrier's MTP lines, FEATURES, the exit STATS, the disk verdict.
LC_ALL=C grep -aE "HV: input: MTP|HV: input: mtp |HV: input: trackpad|HV: input: SMC|HV: input: dart-sbr|HV: T8152: input: internal keyboard|T8152 input|T8152: MTP|HV: input: stream-4|AHCI NVMe: .*(CLEAN|FAILED|UNKNOWN)|Guest exit status|Hypervisor refused|T8152 launch refused|The aura proxy stays up|LATCHED" "$RGO" |
  grep -v "descriptor +" | tr -d '\r' | cut -c1-400 | tail -60 | while read -r l; do say "carrier: $l"; done
LC_ALL=C grep -aE "HV: input: MTP (keyboard|multi-touch) descriptor \+" "$RGO" | tr -d '\r' > "$OUT/descriptors-$TS.txt"
[ -s "$OUT/descriptors-$TS.txt" ] && say "HID descriptors (the M6's own, private): $OUT/descriptors-$TS.txt"
LC_ALL=C grep -aE "HV: input: mtp (frame|keyboard|trackpad) " "$RGO" | tr -d '\r' > "$OUT/frames-$TS.txt"
[ -s "$OUT/frames-$TS.txt" ] && say "frames and translations: $(wc -l < "$OUT/frames-$TS.txt" | tr -d ' ') lines in $OUT/frames-$TS.txt"
# The launcher's own verdict line, the last one: "T8152 AHCI NVMe: CLEAN|FAILED|UNKNOWN: ...".
VERD=$(LC_ALL=C grep -aoE "T8152 AHCI NVMe: (CLEAN|FAILED|UNKNOWN|[A-Z]+): " "$RGO" | tail -1)
CLEAN=0
[ "$VERD" = "T8152 AHCI NVMe: CLEAN: " ] && CLEAN=1
say "NVMe verdict: ${VERD:-none printed}"
if [ -z "$VERD" ] && [ "$KIND" != el2 ]; then
  # A refusal before entry (e.g. --windows-input-require-mtp) detaches without a verdict line:
  # ask the carrier (read-only). CLEAN (3) or DETACHED (0, never attached) are safe to leave.
  NS=$(nvme_state "$DEV" 2>&1 | tail -1); say "NVMe (asked): $NS"
  case "$NS" in "NVMe state 3 "*|"NVMe state 0 "*) CLEAN=1;; esac
fi

# ---- step 5: the panel and the clean exit (P_REBOOT) only after CLEAN; after an EL2 SError only Linux
REBOOTED=1
if [ "$KIND" = el2 ]; then
  say "EL2 SError: the M6 resets itself; keep $SER and $RGO; no fbdump; no further boot today"
elif [ "$CLEAN" = 0 ]; then
  REBOOTED=0
  say "NVMe NOT CLEAN (no 'CLEAN' verdict in $RGO): NO reboot, NO hard reset. The proxy stays up on $DEV;"
  say "  retry the close (run_guest's DETACH is idempotent) before anything else."
elif [ "$MODE" = probe ]; then
  carrier_reboot "$DEV" 2>&1 | tee "$OUT/reboot-$TS.out"
  LC_ALL=C grep -q "reboot sent" "$OUT/reboot-$TS.out" && say "P_REBOOT sent" ||
    { REBOOTED=0; say "P_REBOOT NOT confirmed: waiting for Linux anyway; no hard reset now"; }
else
  $PY "$FBDUMP" "$DEV" "$RGO" "$OUT/screen-$TS.png" "$W/proxyclient" reboot 2>&1 | tee "$OUT/fbdump-$TS.out"
  if ! LC_ALL=C grep -q "reboot sent" "$OUT/fbdump-$TS.out"; then
    carrier_reboot "$DEV" 2>&1 | tee -a "$OUT/fbdump-$TS.out"
  fi
  if LC_ALL=C grep -q "reboot sent" "$OUT/fbdump-$TS.out"; then say "P_REBOOT sent"
  else REBOOTED=0; say "P_REBOOT NOT confirmed: waiting for Linux anyway (it may already be restarting); no hard reset now"; fi
  [ -f "$OUT/screen-$TS.png" ] && say "panel: $OUT/screen-$TS.png"
fi

# ---- step 6: wait for the M6's Linux, stop the reader, the host-side verdict
if [ "$CLEAN" = 1 ] || [ "$KIND" = el2 ]; then
  if [ "$WAITLINUX" = 1 ] || [ "$REBOOTED" = 0 ] || [ "$KIND" = el2 ]; then
    if wait_linux; then say "J804 Linux is back (ssh port open): check its keyboard/trackpad work (RUN cleared by iBoot)"
    else not_back | while read -r l; do say "$l"; done; fi
  fi
fi
[ -f "$OUT/.reader.pid" ] && kill "$(cat "$OUT/.reader.pid")" 2>/dev/null && say "reader stopped"
v() { say "VERDICT $1"; }
G() { LC_ALL=C grep -aq -E "$1" "$RGO"; }
if G "HV: input: MTP up \(keyboard, trackpad\)"; then v "MTP up: keyboard and trackpad"
elif G "HV: input: MTP up \(keyboard\)"; then v "MTP up: keyboard$([ "$KBDONLY" = 0 ] && echo " only (trackpad NOT up: see 'HV: input: MTP trackpad:')")"
else v "MTP NOT up: $(LC_ALL=C grep -a "HV: input: MTP bring-up stopped" "$RGO" | tail -1 | tr -d '\r' | cut -c1-200)"; fi
G "RUN read with every domain already on" && v "note: the MTP domains were already on at ATTACH"
G "translates with attribute" && v "FAIL: a ring page did not translate Normal-NC (attach refused)"
G "LATCHED" && v "FAIL: the MTP latched at run time (keyboard/trackpad released): see the mtp line before it"
if [ "$MODE" = probe ]; then
  L=$(LC_ALL=C grep -a "T8152 input PROBE result" "$RGO" | tail -1 | tr -d '\r')
  v "${L:-no PROBE result line}"
  K=$(LC_ALL=C grep -ac "HV: input: mtp keyboard ->" "$RGO"); T=$(LC_ALL=C grep -ac "HV: input: mtp trackpad ->" "$RGO")
  v "keyboard translations logged $K, trackpad reports logged $T (rate-limited; 0 means nobody typed or touched)"
else
  L=$(LC_ALL=C grep -a "T8152 input: live sources" "$RGO" | tail -1 | tr -d '\r'); v "${L:-no live-sources line (refused before ATTACH?)}"
  L=$(LC_ALL=C grep -a "T8152 input at exit:" "$RGO" | head -1 | tr -d '\r' | cut -c1-300); v "${L:-no exit STATS line}"
  L=$(LC_ALL=C grep -a "HV: input: mtp kbd" "$RGO" | tail -1 | tr -d '\r' | cut -c1-300); v "${L:-no MTP counter line (no internal input seen)}"
  v "owner check: text typed on the M6 appears in Notepad, the pointer follows the trackpad (screen: $OUT/screen-$TS.png)"
fi
v "NVMe $([ "$CLEAN" = 1 ] && echo CLEAN || echo "NOT CLEAN")"
echo "summary: $SUM"
