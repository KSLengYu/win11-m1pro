<!-- SPDX-License-Identifier: MIT -->
# Adding m6input to a Windows image (offline)

Script: `image/m6img.py` (stdlib Python). Without `--execute` every step only
prints what it would do; `plan` (the default) prints all of them and reads
only the image's GPT. Nothing here touches J804 hardware.

## Why offline, why WinRE in QEMU

- Live loading with `drvload` was refused; offline DISM works.
- DISM and bcdedit are Windows tools. WinRE runs them under QEMU TCG
  (hvf did not run the ARM64 WinPE reliably).
- The raw image is never written until `commit`: all work happens in qcow2
  overlays.

## Inputs and paths

| Variable / option | What | Default |
|---|---|---|
| `M6IMG_IMAGE` / `--image` | the raw Windows 11 ARM64 image (GPT, ESP as partition 1) | `~/m6win/win11-m6.img` |
| `M6IMG_WORK` / `--work` | work directory (overlays, run logs, `MANIFEST.txt`) | `~/m6win/m6input-image` |
| `M6IMG_WINPE_BASE` / `--winpe-base` | a FAT boot disk holding a WinPE tree whose `sources/boot.wim` is the image's own WinRE (see below) | `~/m6win/WINPE-stay.img` |
| `M6IMG_EDK2_CODE`, `M6IMG_EDK2_VARS` | QEMU's aarch64 edk2 firmware | Homebrew's on macOS; distro `edk2`/`AAVMF` on Linux |

Host tools: `qemu-system-aarch64`, `qemu-img`, mtools, `wimlib-imagex`,
`iasl`, `osslsigncode`. Disk: the stage overlay stays small (DISM writes a
few MB); the self-test overlay grows with a full desktop boot (the script
wants 12 GiB free); `winpe` needs about 1.2 GiB while building and leaves a
~660 MiB boot image.

### The WinRE base

The setup media's WinPE cannot service an image: every DISM `/Image:` call
fails with `0x80004002` ("Failed to create DismHostManager remote object").
The image's own `Windows\System32\Recovery\Winre.wim` works. Build the base
read-only from the image (Linux shown; partition 3 is the Windows volume of
the reference image):

```sh
losetup -r -P <raw>; ntfs-3g -o ro <loop>p3 /mnt/x; cp /mnt/x/Windows/System32/Recovery/Winre.wim .
mcopy -s -n -m -i <winpe-disk>@@1M ::/EFI ::/boot ::/sources tree/; cp Winre.wim tree/sources/boot.wim
truncate -s 900M WINRE-base.img; mformat -i WINRE-base.img@@1M -F -T $((898*2048)) -c 8 -h 64 -s 32 -v M6WINRE ::
mcopy -s -m -i WINRE-base.img@@1M tree/EFI tree/boot tree/sources ::/
```

## Steps

```sh
tools/build-driver.sh && tools/build-efi.sh
image/make-testcert.sh                      # once; key outside the repository
image/sign-driver.sh [--cert-reg]           # out/pkg/
python3 -I image/m6img.py plan
python3 -I image/m6img.py winpe    --execute
python3 -I image/m6img.py stage    --execute
python3 -I image/m6img.py selftest --execute
python3 -I image/m6img.py commit   --execute --owner-ok WRITE-win11-m6.img
```

1. **winpe**: copies the WinPE tree, adds `winpeshl.ini` + `m6boot.cmd` to
   `boot.wim` (wimlib) and writes a new GPT/FAT32 boot disk. `m6boot.cmd`
   waits for a volume with `\M6INPKG.TAG`, runs its `\job.cmd`, then
   `wpeutil shutdown`.
2. **stage**: hashes the raw image, creates `overlay-stage.qcow2` on it,
   boots WinPE with the overlay on NVMe and a USB FAT payload holding
   `stage.cmd` + the package. `stage.cmd` finds the one Windows volume,
   gives partition 1 of its disk (the ESP, checked on the host) `S:`, runs
   `dism /Image:W:\ /Add-Driver /Driver:...\m6input.inf /ForceUnsigned`,
   checks `/Get-Drivers`, sets and checks `bcdedit /store
   S:\EFI\Microsoft\Boot\BCD /set {default} testsigning on`, and optionally
   imports the test certificate into the offline SOFTWARE hive (ROOT +
   TrustedPublisher). Pass = `M6STAGE-OK` in the payload's `out/stage.log`.
3. **selftest** (proves the package before it is committed):
   `overlay-selftest.qcow2` on top of the stage overlay (throwaway); the
   WinPE job `selftest-prep.cmd` sets `Control\M6Input\SelfTest = 1`; the
   desktop boots through `m6acpild.efi`, which installs the `NTAS2040` SSDT
   without `_CRS` and chains to `bootmgfw.efi`; after the timebox (default
   45 min) `system_powerdown`, then `quit`; the WinPE job `inspect.cmd`
   dumps the enum/service keys and setupapi logs; the host judges:
   - required: `ACPI\NTAS2040` Service `m6input`, ConfigFlags 0,
     `M6InputMode` 2, `M6InputReads` > 0, HID Col01 to kbdhid, Col02/Col03
     to mouhid;
   - reported: Col04 enumerated, `M6InputCapsToggles` >= 2 (kbdhid sent
     Caps Lock LED reports: the bitmap keyboard works end to end),
     `M6SelfTestDone`.
   The verdict goes into `overlay-stage.json` (PASS or FAIL, the stage
   overlay's SHA-256, the staged package hashes); a run marks it RUNNING
   first, so an interrupted run never leaves an old PASS behind.
4. **commit**: refuses unless `--owner-ok WRITE-win11-m6.img` is given,
   the stage job reported `M6STAGE-OK`, a self-test PASS is recorded for
   this exact stage overlay and package, the overlay's backing file is the
   image, and the image's SHA-256 still matches the one taken at stage
   time; then `qemu-img commit` and the SHA-256 after. `--skip-selftest`
   (with `--owner-ok`) drops only the self-test condition and says so.

Every run keeps `run-<job>-<time>/` (serial log, QEMU stderr, screendumps
every 60 s, the payload's `out/`) and appends to `MANIFEST.txt` in the work
directory.

## What the first run established (QEMU 11.1 TCG, Windows 11 ARM64 26100)

- DISM added the package as `oem0.inf` (`HIDClass`) with `/ForceUnsigned`;
  BCD `{default}` testsigning on. The package has no catalog; the offline
  PnP import logs it as unsigned.
- With testsigning on, kernel Code Integrity accepted the self-signed
  embedded signature on `m6input.sys`. The desktop booted through
  `m6acpild.efi` in about 7 minutes (the NVMe target needs a bootindex, or
  edk2 never connects it).
- Self-test counters after 45 min: `M6InputMode` 2, `M6InputReads` 360,
  `M6InputLedWrites` 63, `M6InputCapsToggles` 60, `M6SelfTestCycles` 30,
  `M6SelfTestDone` 1, `M6InputBadReports` 0. Collections:
  `HID\NTAS2040&Col01` kbdhid, `Col02`/`Col03` mouhid, `Col04` enumerated.
  hidclass names the children after the ACPI `_HID`, not VID/PID (the judge
  accepts both).
- `system_powerdown` shut the desktop down within the 300 s grace.

## Failure modes

| Symptom | Cause |
|---|---|
| every DISM `/Image:` call fails `0x80004002` | the base is the setup WinPE, not the image's WinRE |
| `M6STAGE-FAIL windows-volumes:N` | more or fewer than one Windows volume visible to WinPE |
| the self-test desktop never boots | the NVMe target has no bootindex, or the image boots only from AHCI |
| judge FAIL, `M6InputMode` 0 | the SSDT was not installed (`m6acpild.efi` not first in boot order) or the SelfTest switch is missing |
| commit refused | the stage overlay or the image changed since the self-test, or no PASS is recorded |
