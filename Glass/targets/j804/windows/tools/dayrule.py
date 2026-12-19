#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""The SError day rule for every J804 boot script.

Host only: it reads the same day's run_guest-<day>-*.out and session-<day>-*.txt files under the
run root (the session scripts' M6_RUN_ROOT) and never talks to J804. Used by m6-input-session.sh and
gpu-desktop/m6-gpu-desktop-session.sh.

  check --root R --kind K [--date YYYYMMDD] [--owner-day-ok]
        K is the boot about to run:
          gpu-desk  a GPU desktop boot
          desk      another desktop boot (an SError soak, the input desktop)
          winpe     a WinPE boot
          probe     a carrier-only boot with no guest (the input probe)
        Prints notes, then "DAYRULE PASS: ..." (exit 0) or "REFUSED: ..." (exit 1) as the LAST line.
  selftest
        The gate matrix on a fixture root, then a read-only pass over the real records of today
        under --root (when given).

The rules:
  - An EL2 SError (or an EL2 exception: the carrier resets the M6 itself) today in ANY session
    refuses every kind. It is never lifted.
  - A guest SError today in a GPU session of the older layout (a directory named g5-* or g5b-*)
    refuses gpu-desk and desk (no further desktop boot that day). --owner-day-ok lifts it.
  - A guest SError today in any other session (soak arms, input, others) is data for the soak and
    the input desktop, but refuses gpu-desk. --owner-day-ok lifts it.
  - A host ^C (forwarded reason 3) is never an SError.
"""
import argparse
import datetime
import glob
import os
import re
import sys
import tempfile

# =====================================================================================
# ADJUSTABLE: the patterns, in one block.
# =====================================================================================
# run_guest output (carrier "TTY> [ s] ..." lines and run_guest's own lines)
RGO_EL2 = re.compile(r"Unhandled exception|HV: fatal: SError at EL2|^TTY> \[ *[0-9.]+\] Exception: SError")
RGO_GUEST = re.compile(r"forwarded an exception to Python: \{'reason': 2, 'code': 3\b|"
                       r"HV: fatal: guest SError on cpu [0-9]+|^Guest SError [0-9]+/[0-9]+")
# session summaries (each session script's own wording; at the start of a line, after an optional
# "HH:MM:SS " stamp, so that a pass line such as "ok   no SError (guest or EL2)" never matches)
SUM_EL2 = re.compile(r"^(?:[0-9:]{8} )?(?:EL2 SError or exception|EL2 SError: )|^watch ended \(el2\)")
SUM_GUEST = re.compile(r"^(?:[0-9:]{8} )?guest SError at SoC|^GUEST SERROR|"
                       r"forwarded an exception to Python: \{'reason': 2, 'code': 3\b|"
                       r"HV: fatal: guest SError on cpu [0-9]+")
SKIP = "site emulated"
KINDS = ("gpu-desk", "desk", "winpe", "probe")
# =====================================================================================


def classify(path):
    """gpu (a g5-*/g5b-* GPU session directory), soak, input or other."""
    d = os.path.basename(os.path.dirname(path))
    parent = os.path.basename(os.path.dirname(os.path.dirname(path)))
    if d.startswith("g5-") or d.startswith("g5b-"):
        return "gpu"
    if parent == "serror-soak":
        return "soak"
    if parent == "input":
        return "input"
    return "other"


def day_files(root, day):
    pats = []
    for sub in ("gpu/*", "serror-soak/*", "input/*", "*"):
        for name in (f"run_guest-{day}-*.out", f"session-{day}-*.txt"):
            pats.append(os.path.join(root, sub, name))
    seen = []
    for p in pats:
        for f in sorted(glob.glob(p)):
            f = os.path.realpath(f)
            if f not in seen and os.path.isfile(f):
                seen.append(f)
    return seen


def scan(path):
    """(el2 line or None, guest SError line or None) of one file."""
    is_rgo = os.path.basename(path).startswith("run_guest-")
    el2 = guest = None
    with open(path, "rb") as fh:
        for b in fh:
            ln = b.decode("latin-1").rstrip("\r\n")
            if SKIP in ln:
                continue
            if is_rgo:
                if el2 is None and RGO_EL2.search(ln):
                    el2 = ln.strip()[:160]
                if guest is None and RGO_GUEST.search(ln):
                    guest = ln.strip()[:160]
            else:
                body = ln[9:] if ln.startswith("carrier: ") else ln
                if el2 is None and SUM_EL2.search(ln):
                    el2 = ln.strip()[:160]
                if guest is None and (SUM_GUEST.search(ln) or (body is not ln and RGO_GUEST.search(body))):
                    guest = ln.strip()[:160]
            if el2 is not None and guest is not None:
                break
    return el2, guest


def check(root, date, kinds, owner_day_ok):
    """Returns (ok, notes, verdict line). kinds: one kind or a tuple of kinds (all must pass)."""
    if isinstance(kinds, str):
        kinds = (kinds,)
    for k in kinds:
        if k not in KINDS:
            raise ValueError(f"unknown kind {k} ({', '.join(KINDS)})")
    notes = []
    files = day_files(root, date)
    el2 = []
    guest = {"gpu": [], "soak": [], "input": [], "other": []}
    for f in files:
        e, g = scan(f)
        c = classify(f)
        if e:
            el2.append((f, e))
            notes.append(f"EL2 today ({c}): {f}: {e}")
        if g:
            guest[c].append((f, g))
            notes.append(f"guest SError today ({c}): {f}: {g}")
    what = "/".join(kinds)
    if el2:
        f = el2[0][0]
        return False, notes, (f"REFUSED: an EL2 SError or exception today ({f}): no further M6 boot today "
                              f"(not liftable, --owner-day-ok or not)")
    for k in kinds:
        if k in ("gpu-desk", "desk") and guest["gpu"] and not owner_day_ok:
            f = guest["gpu"][0][0]
            return False, notes, (f"REFUSED: a guest SError today in a G5/G5b GPU session ({f}): no further "
                                  f"desktop boot today (--owner-day-ok lifts it on the owner's word)")
        other = guest["soak"] + guest["input"] + guest["other"]
        if k == "gpu-desk" and other and not owner_day_ok:
            f = other[0][0]
            return False, notes, (f"REFUSED: a guest SError today in a {classify(f)} session ({f}): no GPU "
                                  f"desktop boot today (--owner-day-ok lifts it on the owner's word)")
    n_g = sum(len(v) for v in guest.values())
    lifted = " (lifted by --owner-day-ok)" if owner_day_ok and n_g and any(k in ("gpu-desk", "desk") for k in kinds) else ""
    return True, notes, (f"DAYRULE PASS: {what} on {date}: {len(files)} file(s) of the day read, no EL2 SError, "
                         f"{n_g} file(s) with a guest SError{lifted}")


def cmd_check(a):
    try:
        ok, notes, line = check(a.root, a.date, tuple(a.kind.split(",")), a.owner_day_ok)
    except ValueError as e:
        print(f"REFUSED: {e}")
        return 2
    for n in notes:
        print("note: " + n)
    print(line)
    return 0 if ok else 1


# ---------------------------------------------------------------------------------------
def selftest(a):
    fails = []

    def ck(name, cond, info=""):
        print(("ok   " if cond else "FAIL ") + name + (f" ({info})" if info else ""))
        if not cond:
            fails.append(name)

    day = "20991231"
    other_day = "20991230"
    G5_FWD = "Windows guest forwarded an exception to Python: {'reason': 2, 'code': 3, 'info': '0x100093ab9e0'}\n"
    CC = "Windows guest forwarded an exception to Python: {'reason': 3, 'code': 3, 'info': '0x10007c679e0'}\n"
    ABORT3 = ("T8152: the guest session was aborted on a forwarded exception: {'reason': 3, 'code': 3, 'info': "
              "'0x1000951ae50'} (reason 2 = guest exception; code 3 = SError)\n")
    REPORT = "TTY> [1983.237775] HV: fatal: guest SError on cpu 6: host tick on cpu 6, boot CPU 6\n"
    EL2 = "TTY> [1429.229000] Unhandled exception, rebooting...\n"
    G5_PASS_SUM = ("G5 s8 ts=x\nok   no firmware-level event\nok   no SError (guest or EL2)\n"
                   "ok   no launcher or carrier error\nSESSION s8: PASS\n")
    SOAK_SUM0 = "SOAK tick7 ts=x\nSOAK tick7: 0 guest SError(s) on cpu -, no EL2 SError, guest run 3600 s\n"

    def mk(root, rel, text):
        p = os.path.join(root, rel)
        os.makedirs(os.path.dirname(p), exist_ok=True)
        with open(p, "w") as f:
            f.write(text)

    def want(root, kind, ok_want, rx, dayok=False, date=day, label=""):
        ok, _, line = check(root, date, kind, dayok)
        ck(f"{label}: {kind}{' --owner-day-ok' if dayok else ''} -> {'PASS' if ok_want else 'REFUSED'}",
           ok == ok_want and re.search(rx, line) is not None, line)

    with tempfile.TemporaryDirectory() as td:
        # 1. clean root (a ^C G5 session, a clean soak, the abort line naming "code 3 = SError")
        r = os.path.join(td, "clean")
        mk(r, f"gpu/g5-s8/run_guest-{day}-060537.out", "TTY> [1.0] HV: Entering guest at 0x1\n" + CC)
        mk(r, f"gpu/g5-s8/session-{day}-060537.txt", G5_PASS_SUM)
        mk(r, f"serror-soak/tick7/run_guest-{day}-093816.out", CC)
        mk(r, f"serror-soak/tick7/session-{day}-093816.txt", SOAK_SUM0)
        mk(r, f"input/desktop-host-kbd-tp/run_guest-{day}-110115.out", ABORT3 + CC)
        for k in KINDS:
            want(r, k, True, r"^DAYRULE PASS", label="clean root")
        # 2. a guest SError today in a G5 session (the forwarded line only)
        r = os.path.join(td, "g5")
        mk(r, f"gpu/g5-s9/run_guest-{day}-074651.out", G5_FWD)
        mk(r, f"gpu/g5-s9/session-{day}-074651.txt", "G5 s9 ts=x\nok   no SError, launcher or carrier error\n")
        for k, ok in (("gpu-desk", False), ("desk", False), ("winpe", True), ("probe", True)):
            want(r, k, ok, r"G5/G5b GPU session" if not ok else r"^DAYRULE PASS", label="G5 guest SError today")
        for k in ("gpu-desk", "desk"):
            want(r, k, True, r"lifted by --owner-day-ok", dayok=True, label="G5 guest SError today")
        want(r, "gpu-desk", True, r"^DAYRULE PASS", date=other_day, label="G5 guest SError on another day")
        # 3. the same in a G5b session (the merged carrier's report lines)
        r = os.path.join(td, "g5b")
        mk(r, f"gpu/g5b-b-desk/run_guest-{day}-120000.out", REPORT + G5_FWD)
        want(r, "desk", False, r"G5/G5b GPU session", label="G5b guest SError today")
        # 4. guest SErrors today in a soak arm: data for the soak, not for a GPU desktop
        r = os.path.join(td, "soak")
        mk(r, f"serror-soak/tick6/run_guest-{day}-111318.out", REPORT + "Guest SError 1/8 at 0x1: continue\n" + G5_FWD)
        want(r, "desk", True, r"^DAYRULE PASS", label="soak guest SError today")
        want(r, "gpu-desk", False, r"in a soak session", label="soak guest SError today")
        want(r, "gpu-desk", True, r"lifted", dayok=True, label="soak guest SError today")
        # 5. a summary-only record (no run_guest file): the soak's and G5's own wording
        r = os.path.join(td, "sum")
        mk(r, f"serror-soak/tick6/session-{day}-111318.txt",
           "11:46:31 guest SError at SoC 1983.237775, 954.7 s after entry: cpu 6, host tick on cpu 6\n")
        want(r, "gpu-desk", False, r"in a soak session", label="soak summary only")
        r = os.path.join(td, "sum2")
        mk(r, f"gpu/g5b-b-hold/session-{day}-120000.txt", "GUEST SERROR 1: guest SError on cpu 6 at SoC 1500.0\n")
        want(r, "desk", False, r"G5/G5b GPU session", label="G5b summary only")
        # 6. EL2 today: refuses every kind, --owner-day-ok or not; another day passes
        r = os.path.join(td, "el2")
        mk(r, f"d3-run1/run_guest-{day}-032646.out", EL2)
        for k in KINDS:
            want(r, k, False, r"no further M6 boot today", dayok=True, label="EL2 today (top-level session)")
        want(r, "gpu-desk", True, r"^DAYRULE PASS", date=other_day, label="EL2 on another day")
        r = os.path.join(td, "el2sum")
        mk(r, f"g5-s8b/session-{day}-000001.txt",
           "G5 s8b ts=x\nEL2 SError or exception: the M6 resets itself; keep the serial; no further desktop boot today\n")
        want(r, "winpe", False, r"no further M6 boot today", label="EL2 in a G5 summary (C7 fixture layout)")
        r = os.path.join(td, "el2input")
        mk(r, f"input/desktop-host-kbd-tp/session-{day}-110115.txt",
           "watch ended (el2): EL2 SError or exception (the carrier resets the M6 itself)\n")
        want(r, "probe", False, r"no further M6 boot today", label="EL2 in an input summary")
        # 7. pass lines and counts that name SErrors are not SErrors
        r = os.path.join(td, "words")
        mk(r, f"gpu/g5b-b-hold/session-{day}-130000.txt",
           "ok   no SError (guest or EL2)\nok   no launcher or carrier error\nSESSION b-hold: PASS\n")
        mk(r, f"serror-soak/tick7/session-{day}-130000.txt", SOAK_SUM0)
        want(r, "gpu-desk", True, r"^DAYRULE PASS", label="pass lines and a 0-SError soak summary")
        try:
            check(r, day, "desktop", False)
            ck("unknown kind refused", False)
        except ValueError:
            ck("unknown kind refused", True)

    # 8. today's real records (read only): whatever they hold, the rule must be consistent with them
    real = a.root
    today = datetime.datetime.now().strftime("%Y%m%d")
    if real and os.path.isdir(real):
        res = {k: check(real, today, k, False) for k in KINDS}
        for k in KINDS:
            print(f"     real {today} {k}: {res[k][2]}")
        el2 = any("EL2 today" in n for n in res["probe"][1])
        gpu = any("guest SError today (gpu)" in n for n in res["probe"][1])
        ck(f"real {today}: winpe/probe pass unless an EL2 SError today", res["probe"][0] == (not el2))
        ck(f"real {today}: gpu-desk refused when any guest SError or EL2 today",
           res["gpu-desk"][0] == (not el2 and not any("guest SError today" in n for n in res["probe"][1])))
        ck(f"real {today}: desk refused when a GPU-session guest SError or EL2 today",
           res["desk"][0] == (not el2 and not gpu))
    print("DAYRULE SELFTEST " + ("PASS" if not fails else f"FAIL ({len(fails)}): " + "; ".join(fails)))
    return 0 if not fails else 1


def main():
    ap = argparse.ArgumentParser()
    sub = ap.add_subparsers(dest="cmd", required=True)
    c = sub.add_parser("check")
    c.add_argument("--root", required=True)
    c.add_argument("--kind", required=True, help="gpu-desk, desk, winpe or probe (comma-separated: all must pass)")
    c.add_argument("--date", default=datetime.datetime.now().strftime("%Y%m%d"))
    c.add_argument("--owner-day-ok", action="store_true")
    s = sub.add_parser("selftest")
    s.add_argument("--root", default=os.environ.get("M6_RUN_ROOT", ""))
    a = ap.parse_args()
    return {"check": cmd_check, "selftest": selftest}[a.cmd](a)


if __name__ == "__main__":
    sys.exit(main())
