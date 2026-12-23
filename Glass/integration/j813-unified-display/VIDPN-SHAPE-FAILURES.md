# J813 unified VidPN target shape (option Y, sibling X'): failure list

Written 2026-11-17 12:47 EST, before the workflow code. Ruled by the
coordinator: Y for the binary (explicit target, no driver monitor mode at
60 Hz, DescribeAllocation as it is); X' as a ready sibling commit
(NOTSPECIFIED sample target, the sample monitor mode, DescribeAllocation
aligned to it). Workflow `vidpn-shape-run.py`; its OPTION constant selects
the expectations of the commit it ships in.

Evidence each item leans on (dxgkrnl cannot run on the host, so its rules are
modelled one row per hardware observation, AppleDisplayDirectDmmTests.c:6-20):
display-only + explicit target: STATUS_GRAPHICS_INVALID_FREQUENCY (J813 boot
73, J414s 0.5.1.0); display-only + NOTSPECIFIED: accepted, commits
(BasicDisplay on the J813; AppleDisplay 0.7.1.0 boots 84-86: target add 0,
monitor set 2 modes, 1 match); full WDDM2 + NOTSPECIFIED: INVALID_FREQUENCY
(AppleAgxWddm 0.1.155); full WDDM2 + explicit: accepted, commits (0.1.221+);
BML commits only with a monitor mode equal to the target field for field
(0.1.210/0.1.221); two equal monitor modes at 60 Hz: endless reconstruction
(.268/.269, AppleDisplay.c RecommendMonitorModes comment).

## Y (embedded build, the unified owner active)

VS1. Half a configuration: one site still fills or expects the NOTSPECIFIED
     sample while the target add publishes explicit (or the reverse): the
     target add, the cofunc match, the rebuild check, the pinned-shape
     diagnostic, the monitor census, the telemetry slot, the monitor site.
     Case: every site observed in one run agrees on the explicit signal.
VS2. Reconstruction loop: the target set holds the explicit mode while the
     rebuild check compares against NOTSPECIFIED, so NeedsRebuild is set on
     every pass. Case: 25 enumeration passes over every pivot, unpinned then
     pinned; after the first pass no source or target rebuild and no target
     pfnAddMode; a DMM-supplied legacy NOTSPECIFIED constraint is kept.
     Mutant: the rebuild-side match expects the sample shape.
VS3. A driver monitor mode at 60 Hz: RecommendMonitorModes adds a mode equal
     to monitor.sys's EDID mode (two equal modes, the .268/.269 loop) or the
     sample mode (no pair for the explicit target). Case: the monitor set
     is untouched (no create, no add), AgxDiagMonitorAddSkipped = 1,
     AgxDiagMonitorAddStatus not written. Mutant: the monitor site keeps the
     J813 sample block.
VS4. The explicit target does not equal monitor.sys's EDID mode field for
     field (BML's commit condition). Case: the EDID the driver builds for the
     J813 equals, byte for byte, the EDID Windows received on boot 74
     (BasicDisplay's monitor); monitor.sys's mode from its DTD (modelled:
     the arithmetic the J414s 60 Hz census measured equal) equals the
     published target in every compared field; the census counts exactly one
     match in a one-mode set.
VS5. DescribeAllocation reports a different refresh from the target.
     Case: AppleDisplayLibraryGetVSyncFrequency = the target's VSyncFreq
     (3342125/55704).
VS6. The standalone display-only build changes. Check: AppleDisplay.c
     preprocessed with the standalone flags (APPLE_DISPLAY_DIRECT_SESSION=1,
     no APPLE_DISPLAY_EMBEDDED_LIBRARY) is byte-identical before and after;
     the harness built without the embedded macro gives the same trace
     before and after, byte for byte (sample target accepted under the
     display-only rule, sample monitor mode added).
VS7. The J813 raster numbers drift (pclk, totals, reduced ratios). Case: the
     target carries active 2560x1664, total 2640x1688, 267370000 Hz, hsync
     3342125/33, vsync 3342125/55704, the boot 73 figures.
VS8. A rejected target is hidden. Case: under the opposite dxgkrnl rule the
     enumeration fails at TARGET_ADD_MODE with the raw status in
     AgxDiagTargetAddStatus and the telemetry slot; the start is not
     involved (the add sites run in the DDIs, after StartDevice).

## X' (embedded build, sibling commit)

VX1. DescribeAllocation not aligned: GetVSyncFrequency reports the explicit
     raster while the target is NOTSPECIFIED. Case: it reports the target's
     VSyncFreq exactly.
VX2. The sample monitor mode is not the target field for field. Case: the
     monitor site adds one driver/preferred mode equal to the target; the
     census counts it.
VX3. Sites disagree (as VS1/VS2) under the accepting rule. Case: 25 passes,
     no rebuild after the first.
VX4. Under the evidence rule (full WDDM2 rejects NOTSPECIFIED) X' fails at
     the target add; the case states it rather than hiding it.
VX5. The standalone display-only build changes (as VS6).
