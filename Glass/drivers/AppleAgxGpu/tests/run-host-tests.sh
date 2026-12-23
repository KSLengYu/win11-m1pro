#!/bin/sh
# SPDX-License-Identifier: MIT
#
# Host test gate for AppleAgxGpu. This runs every piece of AppleAgxGpu.sys's
# logic that has zero WDK/MMIO/firmware dependency:
#
#   1. src/portable -- the driver's own portable slice (ioctl argument
#      validation, device->VM->BO->queue object-table bookkeeping, and the
#      Windows CTL_CODE <-> ntasi ioctl-id dispatch decode). Equivalent to
#      `make -C src/portable test` (see src/portable/Makefile / the original
#      gpu/agxkmd/Makefile's own `make test` target).
#   2. cores/* -- every GPU driver-core seam this KMD links against
#      (agxkmd.h's #include list) plus the sibling seams this port also
#      vendors per its task brief (agx-genxml-pack-core, kmd-extmem-core,
#      ntagx-shim). Each seam is run standalone via its own, UNMODIFIED
#      Makefile (`make -C cores/<seam> test`) -- these are gate-tested
#      elsewhere and are not touched by this script beyond invocation.
#
# cores/kmd-uapi-conformance-core diffs kmd_uapi.h's struct layout against
# the real upstream asahi_drm.h/drm.h when a local Mesa checkout is available
# (AURORA_MESA_GIT, or the sibling ../mesa). In a standalone Borealis checkout
# without Mesa, that optional cross-repo check is skipped while all 25
# in-tree suites remain mandatory. When AURORA_MESA_GIT (or ../mesa) IS
# present, a missing pinned commit is still a hard failure. Run by hand:
#   make -C cores/kmd-uapi-conformance-core MESA_WORKTREE=/path/to/worktree test

set -eu

root=$(CDPATH= cd -- "$(dirname -- "$0")/.." && pwd)

pass_count=0
fail_summary=""
# All 25 in-tree suites are mandatory; kmd-uapi-conformance-core adds +1 when
# a local Mesa repo is present (AURORA_MESA_GIT or ../mesa).
expected_count=25
ran_count=0

run_suite() {
    label=$1
    dir=$2

    ran_count=$((ran_count + 1))
    echo "==> $label ($dir)"
    if ( cd "$root/$dir" && make test ); then
        pass_count=$((pass_count + 1))
    else
        fail_summary="$fail_summary\n  - $label ($dir)"
    fi
    ( cd "$root/$dir" && make clean ) >/dev/null 2>&1 || true
    echo
}

run_script_suite() {
    label=$1
    dir=$2
    script=$3

    ran_count=$((ran_count + 1))
    echo "==> $label ($dir/$script)"
    if ( cd "$root/$dir" && "$script" ); then
        pass_count=$((pass_count + 1))
    else
        fail_summary="$fail_summary\n  - $label ($dir/$script)"
    fi
    echo
}

# 1. The driver's own portable slice.
run_suite "AppleAgxGpu portable (src/portable)" "src/portable"

# 1b. The start-telemetry record's frozen ABI. Not a cores/ seam: the record
#     is a driver-private contract between src/driver/telemetry.c and a human
#     with a `reg query` hex dump, so it is tested next to the driver.
run_suite "AppleAgxGpu start telemetry" "tests/telemetry"

# 2. Every vendored driver-core seam, standalone, via its own Makefile.
run_suite "agx-cmdstream-core"   "cores/agx-cmdstream-core"
run_suite "agx-async-sync-core"  "cores/agx-async-sync-core"
run_suite "agx-dsd-core"         "cores/agx-dsd-core"
run_suite "agx-bo-backing-core"  "cores/agx-bo-backing-core"
run_suite "agx-sync-wait-core"   "cores/agx-sync-wait-core"
run_suite "agx-resource-core"    "cores/agx-resource-core"
run_suite "agx-recovery-core"    "cores/agx-recovery-core"
run_suite "agx-carveout-core"    "cores/agx-carveout-core"
run_suite "agx-rtkit-transport-core" "cores/agx-rtkit-transport-core"
run_suite "agx-time-core"        "cores/agx-time-core"
run_suite "agx-timestamp-object-core" "cores/agx-timestamp-object-core"
run_suite "agx-uat-core"         "cores/agx-uat-core"
run_suite "agx-genxml-pack-core" "cores/agx-genxml-pack-core"
run_suite "agx-initdata-core"    "cores/agx-initdata-core"
run_suite "agx-hwdata-iomap-core" "cores/agx-hwdata-iomap-core"
run_suite "agx-hwdata-perf-core" "cores/agx-hwdata-perf-core"
run_suite "kmd-uapi-core"        "cores/kmd-uapi-core"
run_suite "kmd-syncobj-core"     "cores/kmd-syncobj-core"
run_suite "kmd-extmem-core"      "cores/kmd-extmem-core"
run_suite "apple-pmgr-core"      "cores/apple-pmgr-core"
run_suite "agx-start-guard-core" "cores/agx-start-guard-core"
run_script_suite "shared AppleRtkit ASC/runtime" "../AppleRtkit" "./tests/run-host-tests.sh"
run_suite "ntagx-shim"           "cores/ntagx-shim"

# The Mesa side of the conformance check: include/ exactly as the pinned commit
# has it, read with `git archive` out of the local Mesa repository
# (AURORA_MESA_GIT, else the repository's sibling ../mesa) into this run's own
# temporary folder. When neither AURORA_MESA_GIT nor a sibling ../mesa repo
# exists (e.g. a standalone Borealis clone), skip cleanly; when a Mesa repo IS
# provided, enforce the pinned commit strictly.
MESA_UAPI_COMMIT=47c7d2f27d3718c43a4c8acee63d6883ecb0fe01
mesa_explicit=${AURORA_MESA_GIT:+1}
mesa_git=${AURORA_MESA_GIT:-$root/../../../mesa}
makefile_pin=$(sed -n 's/^[[:space:]]*pinned=\([0-9a-f]\{40\}\);.*/\1/p' \
    "$root/cores/kmd-uapi-conformance-core/Makefile")
if [ -n "$mesa_explicit" ] || [ -d "$mesa_git/.git" ] || [ -f "$mesa_git/HEAD" ]; then
    expected_count=$((expected_count + 1))
    mesa_missing=
    if [ "$makefile_pin" != "$MESA_UAPI_COMMIT" ]; then
        mesa_missing="the core Makefile pins '$makefile_pin', not $MESA_UAPI_COMMIT"
    elif ! GIT_NO_LAZY_FETCH=1 git -C "$mesa_git" cat-file -e "$MESA_UAPI_COMMIT:include/drm-uapi/asahi_drm.h" 2>/dev/null; then
        mesa_missing="Mesa $MESA_UAPI_COMMIT:include/drm-uapi/asahi_drm.h is not in the local repository $mesa_git"
    fi
    if [ -z "$mesa_missing" ]; then
        mesa_input=$(mktemp -d "${TMPDIR:-/tmp}/apple-agx-gpu-mesa.XXXXXX")
        GIT_NO_LAZY_FETCH=1 git -C "$mesa_git" archive "$MESA_UAPI_COMMIT" include | tar -x -C "$mesa_input"
        ran_count=$((ran_count + 1))
        echo "==> kmd-uapi-conformance-core (cores/kmd-uapi-conformance-core)"
        echo "    Mesa include/ from $MESA_UAPI_COMMIT ($mesa_git) -> $mesa_input"
        if ( cd "$root/cores/kmd-uapi-conformance-core" &&
             make MESA_WORKTREE="$mesa_input" test ); then
            pass_count=$((pass_count + 1))
        else
            fail_summary="$fail_summary\n  - kmd-uapi-conformance-core (cores/kmd-uapi-conformance-core)"
        fi
        ( cd "$root/cores/kmd-uapi-conformance-core" && make clean ) >/dev/null 2>&1 || true
        rm -rf "$mesa_input"
        echo
    else
        echo "==> SKIPPED: kmd-uapi-conformance-core (cores/kmd-uapi-conformance-core)"
        echo "FAIL: kmd-uapi-conformance-core cannot run: input missing: $mesa_missing"
        echo
        fail_summary="$fail_summary\n  - kmd-uapi-conformance-core (cannot run: input missing: $mesa_missing)"
    fi
else
    echo "==> SKIPPED: kmd-uapi-conformance-core (no local Mesa repo at $mesa_git; set AURORA_MESA_GIT to enable)"
    echo
fi

if [ -z "$fail_summary" ] && [ "$pass_count" -ne "$expected_count" ]; then
    fail_summary="\n  - $ran_count of $expected_count declared suites ran"
fi

if [ -n "$fail_summary" ]; then
    echo "FAILED suites:$fail_summary"
    echo "AppleAgxGpu host tests: FAILED, $pass_count/$expected_count suites passed"
    exit 1
fi

echo "AppleAgxGpu host tests: $pass_count/$expected_count suites passed"
