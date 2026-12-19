# Display-first StartDevice (stage D): failure list

Written 2026-11-17 before any stage D workflow or driver code, from the
display-first design (side note j813-unified-startdevice-design.md, section 0,
items 1-22) and extended with the coordinator's rulings of 2026-11-17 (items
23-36). Each item names the gate 4b case that must catch it
(`display-first-run.py`, written next, against this list).

Binding rules on every item: the DCP is never restarted; setPowerState(0) is
never sent; display DART stream 0 gets range invalidates only while scanout is
live (no whole-stream flush); DART error registers are read only; the 40 ms
flip wait (ASI_DIRECT_FLIP_WAIT_US) is unchanged; nothing is launched into the
interactive session and no input is injected.

## From the design (section 0)

DF1. Partial start published: 1 source / 1 child reported while the owner is
     not attached or the mode/caps are not admitted. Case: failure at every
     start boundary reports 0 sources and 0 children, Started false.
DF2. POST lost: POST acquired and then the start fails, or a stop returns an
     empty or wrong DisplayInfo. Case: failure after the owner attached leaves
     POST released; the stop returns the POST address recorded at start.
DF3. DCP restart or setPowerState(0) on any start, failure, stop or power
     path. Case: the model traps either; any trap fails the run.
DF4. Whole-stream flush of stream 0 while scanout is live. Case: model trap.
DF5. DART error registers written or cleared. Case: model trap on any write.
DF6. The 40 ms flip wait changed. Case: source assertion 40000.
DF7. GPU half touched in a display-only start: G17 boot, G17 session, primary
     render state, mailbox, prewarm. Case: the model counts every GPU-side
     call; all must be zero after a display-first start and stop.
DF8. A real UMD registered or interactive users granted access. Case: INF
     source check (DF29).
DF9. DWM on WARP cannot present through the adapter. Hardware only (H1); not
     an offline case. Stated, not covered.
DF10. dxgkrnl GPU-node packets that need firmware. Offline: a render submit
     and a GPU-write declaration are refused and counted (DF24); which
     packets dxgkrnl actually sends is hardware only (H1).
DF11. Caps refusal (code 43). Hardware only; the offline model admits the
     unified caps path unchanged.
DF12. Fabricated vsync or scanline. Case: the start keeps the nominal-cadence
     flip path of cad20df (no change here); source assertion that GetScanLine
     still refuses for J813.
DF13. Arms: a failed check consumes the one-shot arm; an unarmed start goes
     past preflight; a restart in the same boot starts a second epoch.
     Cases: unarmed start refused with both arms intact; a check failure
     before the arm leaves both arms; a second start in the boot is refused
     before any DCP call.
DF14. Preflight opened wholesale (the refusal deleted instead of per-blocker
     admission). Cases: admission record V2 with blocked mask 7 before and the
     mode's mask after; GPU-unified mode still refused (STATUS_NOT_SUPPORTED);
     source assertion that the V1 refusal is kept for every other mode.
DF15. Snapshot released too early. Case: a display-only stop releases no
     snapshot page and no pool page (DF26).
DF16. Failed start leaves windows mapped or tokens leaked. Case: a failure
     injected at each boundary leaves zero mapped tokens in the model.
DF17. Resource shape accepted wrong. Covered by the existing admission
     workflow (run.py --mu, 18 cases); unchanged.
DF18. Competing owners (AURA8180 bound too). Firmware selection; covered by
     the merged Mu workflow (marker cases). Stated.
DF19. Power/idle paths reaching setPowerState. Case: model trap (DF3).
DF20. Coherence gaps between CPU writes and the snapshot copy. Existing
     standard-primary workflow (run-standard.py, 33 checks); unchanged here.
DF21. Offline coverage regressions. Every previously passing workflow
     reruns after each step with counts.
DF22. Evidence lost: a stage not journaled before the next one. Case: the
     display-first journal holds every stage entered, in order, with the
     failing stage and status on a failure.

## From the rulings (2026-11-17)

DF23. Arm mix-up: 'J13U' arms the display-first start, or 'J13D' arms the
     GPU start. Case: J13U alone is refused as today (V1 blocked 7); J13D
     alone (with the DCP arm) admits display-first; both present is refused
     without consuming either.
DF24. GPU-lease blocker closed only on paper. Cases: the admission state
     "no GPU producer" is recorded; a render submit and a v6 primary-write
     declaration in display-first are refused and counted; the model traps
     any access to the nine GPU ranges (map or read/write).
DF25. Cadence limit unstated or abused. Cases: the admission record carries
     cadence as an accepted limit (not "closed"); with a late and with a
     missing frame-done, frames hold, the displayed cookie does not advance
     and nothing is released by time.
DF26. Snapshot pages reclaimed after a display-only stop. Case: after the
     stop the pool is retained, no page is freed, RemoveDevice reports
     reboot-required.
DF27. DCP session arm handling changed. Case: the embedded core still
     consumes its own DcpSessionArm; the start refuses unless both the
     display-first arm and the DCP session arm are present, before consuming
     either.
DF28. Adapter crash snapshot layout broken silently. Fields are appended
     only; the size assertion and its history comment move together.
DF29. INF grants more than the design: it must be Display class, bind only
     ACPI\AURA8171, register the refusing stub as its user-mode driver, keep
     SYSTEM and Administrators only, and contain no arm, burst, TDR or
     display-timeout key, no co-installer, no StartType 0/1. Case: INF
     source check in the workflow. No package, catalog or signature built.
DF30. The DART baseline rule differs from the ruled one. The tree carries
     the ruled change (da648e5); stage D does not touch dart_moved or the
     snapshot code. Case: source sha of dart_moved's region unchanged by
     stage D.
DF31. The display core's two counted polls touched. Case: source assertion
     that J813S_POLL_LIMIT and J813S_RANGE_POLLS are unchanged.
DF32. Firmware facts drift: AURA8171 only with the /chosen marker; ranges
     3-6 at most 16 MiB; pairwise disjoint, 16 KiB aligned; exactly ranges
     3-8 Cacheable (flags 0x20). The preflight's resource admission already
     enforces these (core/agxw_j813_resources.c) [checked]; the admission
     workflow covers them.
DF33. Stop leaves the panel on a snapshot: the display-first stop must take
     the same POST-target path as the unified stop (owner quiesce to POST,
     exact D590, range-invalidate unmaps, OwnerTryStop) through
     AppleDisplayLibraryStopDevice[AndReleasePostDisplayOwnership]. Case:
     the stop calls the display library stop once, after the flip quiesce,
     and a failure there fails the stop closed (retry resumes the stage).
DF34. Display-first stop runs GPU stages (queue retirement, prewarm, ASC
     stop). Case: none of them is called; the stop journal shows only
     submission drain, flip quiesce, display stop.
DF35. KMD drain times lost in display-first (no boot trace). Case: the
     display-first journal carries its own KMD wait record.
DF36. A missing frame-done hangs the stop. The flip quiesce is bounded
     (stage B 3e, 5 s); a stop that cannot quiesce fails closed and retains
     everything; a retry resumes the same stage.
