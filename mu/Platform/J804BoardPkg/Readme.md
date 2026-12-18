# J804BoardPkg

Board-tier ACPI and measured hardware constants for the MacBook Pro (14-inch,
M6, 2026 — `J804` / `T8152` / `Mac18,1`, Board-ID `0x22`).

## Unified 4-Tier Layout

- **Silicon tier**: `Silicon/Apple/T8152FamilyPkg/AcpiTables/CPUAcpiTables.inf`
  (`CSRT.aslc` `T815AIC3`, `MADT_Static.aslc`, `GTDT.aslc`, `PPTT.aslc`)
- **Board tier**: `Platform/J804BoardPkg/AcpiTables/DeviceAcpiTables.inf`
  (`DSDT.asl`, `FADT.aslc`, `DBG2.aslc`, `SMCG.asl`, `KBL.asl`, `SENS.asl`,
  `MTP.asl`, `N1.asl`, `CPUF.asl`, plus `J8MEDCAP`-gated `AUDIO.asl`, `ISP.asl`,
  `MESA.asl`, `ANE.asl`)
- **Chassis family tier**: `Platform/MacBookProFamilyPkg/`
- **Machine tier**: `Platform/MacBookPro2026Pkg/` (built via `Tools/mu-build j804`)

Dynamic tables (`ANS0` `ACPI\NTAS2004`, `BAT0` `ACPI\NTAS0053`, `TYPC`
`ACPI\AURA8158`, `USB4` `ACPI\AURA8159`) are published at runtime by
`AcpiPlatformDxe` from the live Apple Device Tree.
