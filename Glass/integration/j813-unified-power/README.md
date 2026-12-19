# J813 unified owner: ending paths (M2, M1, M4)

Host workflow, offline. `run.py --out DIR` extracts the actual bodies listed
in its docstring from this tree, compiles them with `e2e.c` (clang, ASan and
UBSan, `APPLE_DISPLAY_DIRECT_SESSION=1`) and writes `DIR/result.json`: the
cases, the source checks that pin the mirrored preflight lines, the mutants
and the sha256 of every input. `--before-m1` records a tree before the M1
change (every case outside M1 passes; the M1 cases' failures are listed).

Cases:

- `shutdown_d3_*` (PowerActionShutdown, ShutdownReset, ShutdownOff): monitor
  D3 then adapter D3 on a started unified owner. Success, no bugcheck, no G14
  ASC/RTKit/PMGR/DCP-RTKit entry, no DCP swap (the owner holds the external
  scanout and answers BUSY), the G17 firmware left running, and what is left
  poisoned recorded.
- `shutdown_d3_owner_busy`: the same with the 2 ms poll worker busy.
- `monitor_off_on`: monitor D3 then D0: no swap, no hardware; the wake does
  not promote deferred presents (PanelPowered is FALSE on J813).
  `monitor_off_on_control_no_external`: the same without the external
  scanout held blanks and restores (the BUSY guard is what stops it above).
- `boot157_unarmed_then_armed`, `boundary_armed_admission_refused`: the
  armed-boot flow with the real Remove and AddDevice: refused boot-time start,
  Remove (Stop's G14 entry on a never-started adapter, the claim released),
  the arm, AddDevice, the armed start with no BUSY.
- `same_context_restart_refused`: the restart without Remove is refused at
  the top of the preflight; nothing is consumed.
- `failed_start_remove_*`: a start that consumed its arm (SUCCESS or
  ARM_STUCK) and failed at each later stage; Remove returns
  STATUS_PNP_REBOOT_REQUIRED, runs no stop stage, frees nothing, keeps the
  claim, touches no hardware.
- `before_arm_remove_*`: StartMode FULL set but the arm not consumed (profile
  failure; arm gone at consumption): Remove as today.
- `remove_after_success_unchanged`: the unified stop runs, then
  STATUS_PNP_REBOOT_REQUIRED, as before.

Results are not kept in the tree; the receipt (result.json sha256) goes in the
note that cites the run.
