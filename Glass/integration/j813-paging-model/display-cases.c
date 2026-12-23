/* SPDX-License-Identifier: MIT
 *
 * Part 3, step 5 (item 3, the display cut-off, damage-class): the REAL removal
 * pass of km/AppleAgxWddmDisplay.c (AgxwDisplayServiceApertureRemoval and
 * what it calls there), driven against a stand-in DART. The paging side's
 * wait for it is the paging program's (c7-c7h); this is the display's own
 * half. Output: "PASS|FAIL C <case>: ...", "DISPLAY-REMOVAL END" last.
 */
static AGXW_ADAPTER DA;
static unsigned dfails;
static const char *dcase;

#define DCHECK(cond, ...) do {                                                  \
        printf("%s C %s: ", (cond) ? "PASS" : "FAIL", dcase);                   \
        printf(__VA_ARGS__);                                                    \
        printf("\n");                                                           \
        if (!(cond)) dfails++;                                                  \
    } while (0)

/* Surface n: InUse, its four references at aperture pages first.. (or a
 * snapshot slot's), mapped in the DART, the ledger holding each page. */
static void dsurface(unsigned n, SIZE_T first, BOOLEAN snapshot)
{
    PAGXW_DISPLAY_SCANOUT_SURFACE s = &DA.DisplayScanoutSurfaces[n];

    s->InUse = TRUE;
    s->Allocation = snapshot ? NULL : (HANDLE)(uintptr_t)(0x900u + n);
    s->Handle = (APPLE_DISPLAY_SCANOUT_HANDLE)(uintptr_t)(0x100u + n);
    s->PhysicalReferences = dm_refs[n];
    s->PhysicalReferenceCount = 4u;
    for (unsigned k = 0; k < 4u; k++) {
        dm_refs[n][k].AperturePage = first + k;
        dm_refs[n][k].Retained = 1u;
        dm_refs[n][k].Fallback = snapshot ? AGXW_DISPLAY_REFERENCE_STANDARD_SNAPSHOT : AGXW_DISPLAY_REFERENCE_APERTURE;
        dm_refs[n][k].Record = snapshot ? (PVOID)(uintptr_t)1u : NULL;
        if (!snapshot) dm.hold[first + k]++;
    }
    dm.dart[n] = TRUE;
}

/* Surface 0 over the range [20000, 20004); surface 1 elsewhere; surface 2 a
 * snapshot slot whose references name the same pages (driver pages, never
 * in the range). */
static void dbegin(const char *name)
{
    dcase = name;
    memset(&DA, 0, sizeof(DA));
    memset(&dm, 0, sizeof(dm));
    memset(dm_refs, 0, sizeof(dm_refs));
    DA.DisplayScanoutInterface.InterfaceHeader.Context = &DA;
    DA.DisplayScanoutInterface.UnmapScanout = dm_unmap_scanout;
    DA.DisplayScanoutInterface.QuerySurfaceRetired = dm_query_retired;
    dsurface(0, 20000, FALSE);
    dsurface(1, 30000, FALSE);
    dsurface(2, 20000, TRUE);
}

/* What the paging side does (AgxwApertureRequestLocked, steps 1-2), then one
 * pass of the flip worker. */
static void dremove(void)
{
    AgxwDisplayRevokeApertureRangeLocked(&DA, 20000, 4);
    AgxwDisplayRequestApertureRemoval(&DA);
    AgxwDisplayServiceApertureRemoval(&DA);
}

static int dheld(SIZE_T first) { return dm.hold[first] && dm.hold[first + 1] && dm.hold[first + 2] && dm.hold[first + 3]; }
static int dfree(SIZE_T first) { return !dm.hold[first] && !dm.hold[first + 1] && !dm.hold[first + 2] && !dm.hold[first + 3]; }

int main(void)
{
    setvbuf(stdout, NULL, _IOLBF, 0);

    dbegin("d1_removal_unmaps_then_releases");
    dremove();
    DCHECK(DA.DisplayRevokeActive == 1 && dm.worker_queued >= 1u && !dm.dart[0] && dfree(20000) &&
           strcmp(dm.log, "U0R0") == 0 && dm.released_while_mapped == 0 && DA.DisplayApertureRemovalState == 1 &&
           DA.DisplayApertureRemovalRequested == 0 && DA.DisplayPathLost == 0,
           "a cached surface over the range is removed from the display's translation first, then its pages are "
           "released; the removal is reported done (log %s, state %ld, requested %ld, lost %ld)", dm.log,
           (long)DA.DisplayApertureRemovalState, (long)DA.DisplayApertureRemovalRequested, (long)DA.DisplayPathLost);
    DCHECK(dm.dart[1] && dheld(30000) && dm.dart[2] && DA.DisplayScanoutSurfaces[2].InUse,
           "a surface outside the range and a snapshot slot are left as they are (mapped %u %u)", dm.dart[1], dm.dart[2]);
    AgxwDisplayEndApertureRevokeLocked(&DA);
    DCHECK(DA.DisplayRevokeActive == 0, "the revoke ends with the unmap (active %ld)", (long)DA.DisplayRevokeActive);

    dbegin("d2_removal_on_screen_marks_lost");
    dm.on_screen[0] = TRUE;
    dremove();
    DCHECK(!dm.dart[0] && dfree(20000) && DA.DisplayApertureRemovalState == 2 && DA.DisplayPathLost == 1 &&
           dm.released_while_mapped == 0,
           "a surface on screen is removed all the same (no switch to a driver buffer exists) and the display path "
           "is marked lost (state %ld, lost %ld, log %s)", (long)DA.DisplayApertureRemovalState,
           (long)DA.DisplayPathLost, dm.log);

    dbegin("d3_unmap_scanout_fails_keeps_pages");
    dm.unmap_fails[0] = TRUE;
    dremove();
    DCHECK(dm.dart[0] && dheld(20000) && strchr(dm.log, 'R') == NULL && DA.DisplayApertureRemovalState == 3 &&
           DA.DisplayRemovalFailureSurface == 0x100 && DA.DisplayRemovalFailureStatus == STATUS_DEVICE_HARDWARE_ERROR &&
           DA.DisplayApertureRemovalRequested == 0,
           "a failed UnmapScanout releases nothing: the pages stay held, the surface is named, the removal failed "
           "(state %ld, log %s, surface 0x%llx)", (long)DA.DisplayApertureRemovalState, dm.log,
           (unsigned long long)DA.DisplayRemovalFailureSurface);

    dbegin("d4_pending_present_deferred");
    DA.DisplayPendingPresent.InUse = 1;
    DA.DisplayPendingPresent.Surface = &DA.DisplayScanoutSurfaces[0];
    dremove();
    {
        int kept = dm.dart[0] && dheld(20000) && DA.DisplayApertureRemovalState == 0 &&
                   DA.DisplayApertureRemovalRequested == 1 && DA.DisplayScanoutSurfaces[0].InUse;
        DA.DisplayPendingPresent.InUse = 0;          /* the present drains; its completion wakes the worker */
        AgxwDisplayServiceApertureRemoval(&DA);
        DCHECK(kept && !dm.dart[0] && dfree(20000) && DA.DisplayApertureRemovalState == 1 &&
               DA.DisplayApertureRemovalRequested == 0,
               "a surface a pending present names is left for a later pass (its slot not reused under it), which "
               "removes it once the present has drained (kept %d, state %ld)", kept,
               (long)DA.DisplayApertureRemovalState);
    }

    printf("DISPLAY-REMOVAL END failures=%u\n", dfails);
    return 0;
}
