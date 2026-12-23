<!-- SPDX-License-Identifier: MIT -->
# J804 Windows host tools

Host-side tools for running Windows 11 ARM64 on J804 under the EL2 carrier,
and for building and checking the guest images in QEMU. Nothing here holds
per-machine data: every host path, artifact and machine value comes from the
environment, and the scripts refuse to start when one is missing.

| Tool | Touches J804 | What it does |
|---|---|---|
| `m6-input-session.sh probe\|desktop` | **yes** | keyboard/trackpad session: the carrier brings the MTP up; `probe` logs frames with no guest (disk read-only), `desktop` runs the Windows desktop from the NVMe-backed disk partition |
| `gpu-desktop/m6-gpu-desktop-session.sh <image>` | **yes** | the RAM-route GPU desktop: image upload into the carrier's RAM store, scanout carrier, GPU in mode g2, internal input |
| `gpu-desktop/gpu-desktop-image.py build` | no (QEMU) | prepares a GPU desktop image from a base image with a WinRE job |
| `gpu-desktop/gpu-desktop-qemu.py <image>` | no (QEMU) | smoke-boots a GPU desktop image in QEMU through the display SSDT injector |
| `qemu-desktop/qemu-desktop-run.py` | no (QEMU) | one build/sign/prep/boot/inspect iteration of the WDDM driver + UMD desktop in QEMU |
| `qemu-desktop/build-umd.sh` | no | cross-builds the D3D10/11 UMD (mesa d3d10umd) for aarch64-w64-mingw32 in a container |
| `dayrule.py check\|selftest` | no | the SError day rule every boot script runs first |
| `fbdump.py`, `scandump.py` | reads memory over the proxy | the carrier's BGRA shadow / the panel's A2R10G10B10 scanout surface as PNG after the guest stopped |
| `serial-reader.py` | no | captures the guest's COM0 output from aura's vUART CDC port |
| `lib/m6winlib.py` | no | shared QEMU, payload-disk, signing and disk-gate helpers |
| `qemu-display/` | no | the QEMU-only display SSDT injector (UEFI app + ASL) |

The guest scripts under `gpu-desktop/guest/` and `qemu-desktop/guest/` run
inside Windows or WinRE. Their `C:\g6w`, `C:\g6x`, `C:\g6u` and `C:\g6d`
directories and the `G6H-`/`G6D-` markers are interface names that the
drivers' tools read; keep them.

## Configuration

Session scripts (the two that drive J804):

| Variable | Meaning |
|---|---|
| `J804_PRIVATE_DATA` | per-machine data root that aura's `run_guest.py` reads (for example `d5/windows-partition.env`); never inside a repository |
| `M6_RUN_ROOT` | session records and the day rule's input (default `$J804_PRIVATE_DATA`) |
| `M6_AURA_DIR` | aura worktree at the carrier's commit; must have no local changes in `proxyclient/` or `src/` |
| `M6_CARRIER`, `M6_CARRIER_SHA256` | the carrier binary built from that worktree and its SHA-256 |
| `M6_FD`, `M6_FD_SHA256` | the matching Mu FD and its SHA-256 (the no-USB input FD for the input session, the scanout FD for the GPU session) |
| `M6_SESSION_DIR` | J804's proxy session tools: `session.sh enter`, `leave2.sh`, `logs/current-device` |
| `J804_HOST` | J804's Linux address, to wait for its ssh port after the session (default: `J804_HOST=` in `$J804_PRIVATE_DATA/local.env`) |
| `M6_TP_FW` | the trackpad firmware container lifted from this machine's own macOS at run time; required unless `--kbd-only`; refused inside a git repository |
| `M6_WINDOWS_PARTITION` | GPT partition name of the Windows disk (default `Windows-M6`; always by name, never by number) |
| `M6_GUEST_RAM` | guest RAM window (default `0x1013c000000:0x1059d600000`) |
| `M6_CAPS`, `M6_CAPS2` | the carrier capability words the gate expects |
| `M6_GPU_IMAGES` | GPU desktop images (`<name>.img` + `<name>.sha256`) |
| `M6_GPU_STORE`, `M6_GPU_POOL_MIB` | `--windows-ahci-store-size`, `--windows-gpu-pool-mib` |
| `M6_PYTHON` | Python with pyserial and Pillow for the proxy tools (default `python3`) |

Image and QEMU tools: `M6_WORK_DIR` (run directories), `M6_WINRE_BOOT` (the
WinRE job disk: `drivers/m6input/image/m6img.py winpe --winpe-base <WinRE
base>`, see `drivers/m6input/docs/IMAGE.md`), `M6_TESTSIGN_DIR` (test
certificate from `drivers/m6input/image/make-testcert.sh`),
`M6_GPU_BASE_IMAGE`, `M6_G18_TREE`, `M6_UMD_DLL`, `M6_HK_DIR`,
`M6_GPU_REPLAY_DIR`, `M6_MESA_TREE`, `M6_UMD_IMAGE`, `M6_EDK2_DIR`, `LLVM`.
Each script's header lists what it reads.

## Rules the session scripts enforce

- At least 10 GiB free on `/` of this Mac before anything starts.
- The carrier, FD and image hashes match; the aura worktree is clean.
- No other `run_guest.py` or session script is running.
- The day rule passes (`dayrule.py`): an EL2 SError today in any session
  refuses every further boot that day.
- `--gates-only` runs every host-side gate and stops before J804 is touched.
- J804 enters the proxy through iBoot (so the MTP's RUN bit is clear), the
  carrier is chainloaded in place, then a gate checks its base, capability
  words and that the MTP is not already running, and starts all 12 CPUs.
- The only way out once the MTP runs is a reboot through the carrier
  (`P_REBOOT`). The input session reboots only after the disk verdict
  `AHCI NVMe: ... CLEAN`; otherwise the proxy stays up and nothing is reset.

## Failure modes

| Symptom | Meaning | What to do |
|---|---|---|
| `REFUSED: set ...` | a required variable is missing | set it; nothing was touched |
| `BAD CARRIER HASH` / `does not match M6_FD_SHA256` | the artifact is not the one named | rebuild or fix the hash |
| `ENTER FAILED` | J804 did not reach the proxy | `session.sh status`; no hard reset |
| `GATE FAIL: the MTP is already running` | the last session left RUN set | reboot through iBoot first |
| `GATE FAIL: CAPS2 ...` | the chainloaded carrier lacks a needed device | wrong carrier for this session |
| `no guest entry within ...` | the upload or the launcher stalled | read `run_guest-*.out`; the carrier reboot follows |
| `NVMe NOT CLEAN` | the disk was not closed cleanly | retry the close; do not reset |
| panel black for minutes after entry | Windows is still loading on the RAM/AHCI route | wait; read the serial capture |
| `J804 Linux not back after 5 min` | network, the Thunderbolt bridge or Bonjour on this Mac, then the proxy | check this Mac's side first, then `session.sh status` |
