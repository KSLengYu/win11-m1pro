# aurora-offscreen-test.exe

The off-screen test program of the J813 combined driver package (step 3): it
draws a known pattern into a 64x64 target through Microsoft's D3D11 runtime,
our AuroraD3D11Triton.dll, DXVK and Mesa, reads it back and compares every
pixel. It shows nothing on screen. Why each guard exists: FAILURE-MODES.md.

## For the sheet's author

- A missing result file is read as a crash, never as "not run".
- The sheet records the exit code and the result file, both, for every run.
- Boot 1 is judged PASS only on code 20 with one of the four reasons (removed, hung, reset, driver-internal error), that is `cause=device-removed`, `cause=device-hung`, `cause=device-reset` or `cause=driver-internal-error` in the result file. Any other code or reason is not a pass of boot 1.

## Running it

    aurora-offscreen-test.exe --out <file> [--timeout-ms 1000..600000]

- Start it with the guest agent's own plain CreateProcess: the payload, which
  the agent runs in its own powershell.exe as it runs every payload, calls
  .NET Process.Start with UseShellExecute=$false and CreateNoWindow=$true. The
  program then runs in the agent's own session and on the agent's own token,
  with no token, session, window-station or desktop argument; nothing is shown
  and nothing runs in the user's session. If that session cannot get a
  Direct3D device on our adapter, the result is code 10 (`no-device`): a
  finding for the next boot's design, not something to work around.
- Keep the image name `aurora-offscreen-test.exe`: the DLL
  admits this process by that name and the driver-key value
  AgxwFirstDrawTest = 0x4631334A only.
- Start it with no VK_, MESA_, AGX_, ASAHI_, DXVK_ or HONEYKRISP_ variable in
  its environment (else code 50, with the names in the file).
- The default limit is 60000 ms. The sheet waits at least the limit plus
  5000 ms (the watchdog's own grace is 3000 ms) before it gives up on the
  process.

## Exit codes (and the first word of the result file)

| code | word | meaning |
|---|---|---|
| 0 | `pass` | every pixel equals the pattern |
| 10 | `no-device` | no adapter of ours, D3D11CreateDevice failed, or the device is not ours |
| 20 | `submit-refused` | the flush was issued, then the device reported removed, hung, reset or driver-internal error |
| 21 | `map-error` | flushed, device alive, the read-back Map failed otherwise |
| 22 | `device-lost-before-submit` | a device loss before the program's flush |
| 23 | `no-completion` | flushed, device alive, still drawing at the end of the wait |
| 24 | `device-lost-other` | flushed, then a loss for none of the four reasons |
| 30 | `readback-differs` | Map worked and pixels differ (count, first pixel, value, expected) |
| 40 | `timeout` | the watchdog fired; the phase that hung is named |
| 50 | `setup-error` | ours to fix: arguments, output folder, image name, environment, System32 DLLs, shaders, a failing call on a live device |
| 60 | `crash` | an unhandled exception or abort (code and address) |

## The result file

The first line is exactly `<word> code=<n> phase=<phase>`; then `key=value`
lines in a fixed order (cause, refused-env-count and refused-env, call and hr,
removed, luid, dll, differ, exception, wait-ms, timeout-ms and elapsed-ms,
marker, message). ASCII or UTF-8, no BOM, LF line ends. It is written to
`<file>.tmp` and renamed into place, so a file that exists is complete.

## Building and checking (desk)

- `build.sh`: called by tools/one-tree/build-package.py; reproducible
  (PE timestamp SOURCE_DATE_EPOCH), checks the version marker once, console
  subsystem, kernel32 and CRT imports only.
- `run-host-tests.sh`: the dry run on the Mac, one check per row of
  FAILURE-MODES.md marked host or source, natively and under ASan/UBSan.
