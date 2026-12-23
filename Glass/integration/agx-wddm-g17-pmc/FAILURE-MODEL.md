# J813 PMC memory/fabric floor for G17 work: failure model

Written before `core/agxw_agx3_pmc.c`. Reference: public Linux e50ba38
`drivers/pmdomain/apple/pmc.c` (T8142 layout), `drivers/soc/apple/clpc.c`
(T8142 table, GPU input), `arch/arm64/boot/dts/apple/t8142-j813.dts` (PMC
node), `drivers/gpu/drm/asahi/m5/drm.rs` (M5ClpcInput).

Why: on T8142, once the PMP runs, its vote drops the DRAM controller (DCS)
and fabric to state 0 and nothing else raises them for the GPU (Linux
clpc.c: a 4K fill takes 5.1 ms instead of 0.9 ms). Linux's CLPC holds DCS 7
/ fabric 4 while M5 work is in flight. Under Windows nothing does, and every
failed J813 job coincides with GFX1's utilization controller boosting.

Layout (T8142): voters region 0x3_8270_0000 (0x10000), agent n's floor word
at n * 0x4000 (4 bits per rail: DCS bits 3:0, SOC 7:4, DISP 11:8); rails
region 0x3_8280_6000 (0x3000), per-agent honoured state at 4n, per-rail
interface enable word at 0x2000 + 4r (bit n = agent n). Agents: 0 PMP,
1 CLPC, 2 (dynamic), 3 AP; 4 agents, 3 rails; no pending handshake.

Capture

1. Write anything while capturing; read outside the 4 floors, 4 states and
   3 enable words; or skip the capture before and after the work.

Raise (CLPC-style GPU input)

2. Vote through any agent but CLPC (1), or change the PMP (0), AP (3) or
   dynamic (2) floors, the DISP rail, or any bit of the CLPC word outside
   DCS and SOC.
3. Vote anything but DCS 7 and SOC 4 (the T8142 table top), or leave the
   CLPC agent disabled on DCS or SOC (its floor would be ignored): enable
   only bit 1 of those two enable words, nothing else.
4. Accept a write that did not stick: every floor and enable write is read
   back (as macOS and Linux do); a mismatch restores what was changed and
   reports, and the work runs without a floor.
5. Raise twice, or restore something never raised.

Restore

6. Leave the floor raised or the enables changed after the work: restore
   the exact previous CLPC floor bits and enable bits, also after a failed
   job, and verify by read-back.
7. Restore bits someone else changed meanwhile: only the bits the raise
   changed are put back (read-modify-write of exactly those bits).
