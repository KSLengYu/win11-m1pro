/* SPDX-License-Identifier: MIT
 *
 * Part 8 (boot 178's list, Paging.c and the core): the cases of
 * FAILURE-MODES-178-paging.md. Included by run.py after cases.c, in the same
 * program, so every helper of cases.c is in scope; its entry is
 * cases_178_paging().
 */
#include <sys/wait.h>
#include <unistd.h>


/* Helpers: a frame's bytes all equal to `b`; the 16 KiB of allocation
 * `alloc`'s page group starting at `page`. */
static int p8_all(const uint8_t *f, uint8_t b)
{
    for (unsigned i = 0; i < 16384u; i++) if (f[i] != b) return 0;
    return 1;
}

/* The legacy backend, ready for paging (its readiness needs the G14
 * hardware graph started and the kernel UAT root configured). */
static void p8_legacy(void)
{
    model.g14 = TRUE;
    A.HardwareState.started = 1u;
    A.UserUat.kernel_root_configured = 1u;
}

/* X's frame as v_bytes left it. */
static int p8_x_intact(const uint8_t *f)
{
    for (unsigned i = 0; i < 16384u; i++) if (f[i] != (uint8_t)(i * 7u + 3u)) return 0;
    return 1;
}

/* V1 (FILL, backing live): the paging process's leaf 0 (X's page) made to
 * name Y's frame, as a stale rebuild would; a fill of X through it. Y is
 * never written; X's own pages get the pattern through X's backing; nobody
 * needs marking. */
static void p8_virtual_frame_of_another_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_frame_of_another_allocation");
    ok = v_tables(x, y);
    v_bytes(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    if (leaf != NULL) twin_set(leaf, 0, twin_get(leaf, 1));  /* leaf 0 now names Y's first frame */
    marks = process_marks(&d);
    s = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    CHECK(ok && leaf != NULL && NT_SUCCESS(s) && v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) &&
              p8_all(v_frame((uintptr_t)x, 0), 0x5au) && A.PagingVirtualNotOwned == 1 && process_marks(&d) == marks,
          "a FILL moves no byte through a leaf that is not X's now: Y is untouched, the fill is done through X's own "
          "live pages, nobody marked (tables %d, 0x%08x, not owned %ld, marks %ld->%ld)", ok, s,
          (long)A.PagingVirtualNotOwned, (long)marks, (long)process_marks(&d));
}

/* V1 (FILL, backing unmapped): W never mapped; a fill of W through leaf 0
 * (X's page). No byte anywhere: W's pages are not W's now. */
static void p8_virtual_fill_backing_unmapped(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    NTSTATUS s;
    int ok;

    begin("C", "p8_virtual_fill_backing_unmapped");
    ok = v_tables(x, y);
    v_bytes(x, y);
    model_add_allocation(w);
    memset(v_frame((uintptr_t)w, 0), 0xee, 16384u);
    s = v_fill(w, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    CHECK(ok && NT_SUCCESS(s) && model.frame_ops == 0u && p8_x_intact(v_frame((uintptr_t)x, 0)) &&
              p8_all(v_frame((uintptr_t)w, 0), 0xeeu) && model.gpu_off_calls == 0u,
          "a FILL not established whose backing is unmapped writes no byte anywhere (tables %d, 0x%08x, frame ops %u)",
          ok, s, model.frame_ops);
}

/* V1 (TRANSFER, destination not established): X copied onto a page Y maps.
 * X's live pages are zeroed and X's owner marked. */
static void p8_virtual_transfer_to_another_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_transfer_to_another_allocation");
    ok = v_tables(x, y);
    v_bytes(x, y);
    marks = process_marks(&d);
    s = v_transfer(x, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 16384u);
    CHECK(ok && NT_SUCCESS(s) && v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) &&
              p8_all(v_frame((uintptr_t)x, 0), 0u) && A.PagingVirtualNotOwned == 1 && process_marks(&d) > marks,
          "a TRANSFER of X onto a page Y maps moves no byte through it: X's live pages are zeroed through X's backing "
          "and X's owner marked (tables %d, 0x%08x, not owned %ld, marks %ld->%ld)", ok, s,
          (long)A.PagingVirtualNotOwned, (long)marks, (long)process_marks(&d));
}

/* V1 (TRANSFER, source cannot be read): leaf 1 (Y's page) made to name
 * X's frame; a transfer of Y from it onto leaf 2 (Y's). */
static void p8_virtual_transfer_source_unreadable(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_transfer_source_unreadable");
    ok = v_tables(x, y);
    v_bytes(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    if (leaf != NULL) twin_set(leaf, 1, twin_get(leaf, 0));  /* leaf 1 now names X's frame */
    marks = process_marks(&d);
    s = v_transfer(y, 0, 16384u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
    CHECK(ok && leaf != NULL && NT_SUCCESS(s) && p8_x_intact(v_frame((uintptr_t)x, 0)) &&
              p8_all(v_frame((uintptr_t)y, 0), 0u) && v_untouched(v_frame((uintptr_t)y, 4), 0, 16384) &&
              process_marks(&d) > marks,
          "a TRANSFER whose source cannot be read leaves zeros in Y's live pages, through Y's backing, and Y's owner "
          "marked (tables %d, 0x%08x, marks %ld->%ld)", ok, s, (long)marks, (long)process_marks(&d));
}

/* V2 (H1): leaf 0 revoked (X's range unmapped with no invalidating UPDATE),
 * W mapped at the same offsets, a fill of W through the VA VidMm still
 * maps: done through W's own pages, never refused. */
static void p8_virtual_no_leaf_marks_owner(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    NTSTATUS s[3];
    int ok;

    begin("C", "p8_virtual_no_leaf_marks_owner");
    ok = v_tables(x, y);
    model_add_allocation(w);
    s[0] = vidmm_unmap(&dev, x, 20000, 4);
    s[1] = vidmm_map(&dev, w, 20000, 4, 0, NULL);
    memset(v_frame((uintptr_t)w, 0), 0xee, 16384u);          /* another process's old data */
    s[2] = v_fill(w, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    CHECK(ok && all_success(s, 3) && p8_all(v_frame((uintptr_t)w, 0), 0x5au) && A.PagingVirtualNoLeaf == 1 &&
              A.PagingPoisoned == 0,
          "a FILL whose address lost its leaf to our own revoke is not refused: it is done through W's own live "
          "pages (tables %d, 0x%08x, no leaf %ld)", ok, s[2], (long)A.PagingVirtualNoLeaf);
}

/* V3, V8: an allocation the driver cannot resolve. A FILL writes nothing
 * and needs no mark; a TRANSFER has nobody to mark, so the adapter dies. */
static void p8_virtual_unresolved_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_virtual_unresolved_allocation");
    ok = v_tables(x, y);
    s[0] = v_fill((HANDLE)0x13ff, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    CHECK(ok && NT_SUCCESS(s[0]) && model.frame_ops == 0u && model.local_virtual_ops == 0u &&
              A.PagingVirtualUnresolved == 1 && model.gpu_off_calls == 0u,
          "a FILL naming an allocation the driver cannot resolve goes to no refusing path and writes nothing "
          "(tables %d, 0x%08x, local %u, unresolved %ld)", ok, s[0], model.local_virtual_ops,
          (long)A.PagingVirtualUnresolved);
    s[1] = v_transfer((HANDLE)0x13ff, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 16384u);
    /* T5 (the two-phase table): nothing of it is live, so nothing can leak
     * and nobody needs marking; T7 and T8 carry the off where a piece is. */
    CHECK(NT_SUCCESS(s[1]) && model.local_virtual_ops == 0u && model.frame_ops == 0u &&
              A.PagingVirtualUnresolved == 2 && model.gpu_off_calls == 0u && A.G17GpuOff == 0,
          "a TRANSFER of it with nothing live writes nothing and leaves the adapter alive (0x%08x, offs %u)",
          s[1], model.gpu_off_calls);
}

/* V4, V6, T9: a fill over Y's two pages whose second chunk fails (not
 * expected in the kernel: the reserved window): that chunk is zeroed where
 * it can be, the write counted, and Y's owner marked. */
static void p8_virtual_midway_failure(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_midway_failure");
    ok = v_tables(x, y);
    memset(v_frame((uintptr_t)y, 4), 0xee, 16384u);
    marks = process_marks(&d);
    model.frame_fail_at = 2u;
    s = v_fill(y, 0, 32768u, 0x5a5a5a5au, U_LEAF_VA + 16384u);
    CHECK(ok && NT_SUCCESS(s) && p8_all(v_frame((uintptr_t)y, 0), 0x5au) && p8_all(v_frame((uintptr_t)y, 4), 0u) &&
              A.PagingVirtualZeroMarked == 1 && A.PagingVirtualWriteFailures == 1 && process_marks(&d) > marks &&
              A.PagingPoisoned == 0,
          "a failure after the first byte never reports success over old data: the rest is zeroed through Y's own "
          "pages and Y's owner marked (tables %d, 0x%08x, midway %ld, marks %ld->%ld, first 0x%02x rest 0x%02x, "
          "poisoned %ld)", ok, s, (long)A.PagingVirtualZeroMarked, (long)marks, (long)process_marks(&d),
          v_frame((uintptr_t)y, 0)[0], v_frame((uintptr_t)y, 4)[0], (long)A.PagingPoisoned);
}

/* V7: the legacy backend keeps its old behaviour. */
static void p8_virtual_legacy_unchanged(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_virtual_legacy_unchanged");
    ok = v_tables(x, y);
    s[0] = vidmm_unmap(&dev, x, 20000, 4);                  /* leaf 0 revoked */
    p8_legacy();
    s[1] = v_fill(y, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);    /* no leaf there now */
    CHECK(ok && s[0] == 0 && !NT_SUCCESS(s[1]) && A.PagingFailureStatus == STATUS_INVALID_ADDRESS &&
              A.PagingVirtualNoLeaf == 0 && model.gpu_off_calls == 0u && model.frame_ops == 0u,
          "on the legacy backend the conversion does not apply: a VIRTUAL op with no leaf is refused as before "
          "(tables %d, 0x%08x, internal 0x%08lx, no leaf %ld)", ok, s[1], (unsigned long)A.PagingFailureStatus,
          (long)A.PagingVirtualNoLeaf);
}

/* The two-phase table (FAILURE-MODES-178-paging.md), rows without a case
 * above. */

/* T4: a FILL over Y's two pages, the second under the display's revocation:
 * the first gets the pattern through its leaf, the second (not the
 * allocation's now) nothing, and nobody is marked. */
static void p8_virtual_fill_revoked_mid_range(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_fill_revoked_mid_range");
    ok = v_tables(x, y);
    v_bytes(x, y);
    A.DisplayRevokeFirstPage = 20104;                          /* Y's second group */
    A.DisplayRevokePages = 4;
    A.DisplayRevokeActive = 1;
    marks = process_marks(&d);
    s = v_fill(y, 0, 32768u, 0x5a5a5a5au, U_LEAF_VA + 16384u);
    A.DisplayRevokeActive = 0;
    CHECK(ok && NT_SUCCESS(s) && p8_all(v_frame((uintptr_t)y, 0), 0x5au) && v_untouched(v_frame((uintptr_t)y, 4), 0, 16384) &&
              process_marks(&d) == marks && model.gpu_off_calls == 0u && A.PagingVirtualNotLive == 4,
          "a FILL whose second page is under revocation is done on its live page and writes nothing under revocation "
          "(tables %d, 0x%08x, first 0x%02x second 0x%02x, not live %ld, marks %ld->%ld)", ok, s,
          v_frame((uintptr_t)y, 0)[0], v_frame((uintptr_t)y, 4)[0], (long)A.PagingVirtualNotLive, (long)marks,
          (long)process_marks(&d));
}

/* T4: a FILL over Y's second group and the next page, which no leaf and no
 * entry of Y gives: the first is done, the second gets nothing. */
static void p8_virtual_fill_uncovered_page(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_fill_uncovered_page");
    ok = v_tables(x, y);
    v_bytes(x, y);
    marks = process_marks(&d);
    s = v_fill(y, 16384u, 32768u, 0x5a5a5a5au, U_LEAF_VA + 32768u);
    CHECK(ok && NT_SUCCESS(s) && p8_all(v_frame((uintptr_t)y, 4), 0x5au) && v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) &&
              process_marks(&d) == marks && model.gpu_off_calls == 0u && A.PagingVirtualNoLeaf == 1 &&
              A.PagingVirtualNotLive == 4,
          "a FILL whose second page no entry of the allocation maps is done on its live page and writes nothing past "
          "it (tables %d, 0x%08x, no leaf %ld, not live %ld, marks %ld->%ld)", ok, s, (long)A.PagingVirtualNoLeaf,
          (long)A.PagingVirtualNotLive, (long)marks, (long)process_marks(&d));
}

/* T5: a TRANSFER whose first page is established on both sides and whose
 * second page's destination has no leaf and nothing live: the first is
 * copied, the second gets nothing, nobody is marked. */
static void p8_virtual_transfer_live_part(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    uint8_t *fy1, *fy2;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok, same = 1;

    begin("C", "p8_virtual_transfer_live_part");
    ok = v_tables(x, y);
    v_bytes(x, y);
    fy1 = v_frame((uintptr_t)y, 0);
    fy2 = v_frame((uintptr_t)y, 4);
    for (unsigned i = 0; i < 16384u; i++) fy1[i] = (uint8_t)(i * 5u + 1u);
    marks = process_marks(&d);
    s = v_transfer(y, 32768u - 8u, 16u, U_LEAF_VA + 16384u + 16376u, U_LEAF_VA + 32768u + 16376u);
    for (unsigned i = 16376u; i < 16384u; i++) if (fy2[i] != fy1[i]) same = 0;
    CHECK(ok && NT_SUCCESS(s) && same && v_untouched(fy2, 0, 16376) && process_marks(&d) == marks &&
              model.gpu_off_calls == 0u && A.PagingVirtualNoLeaf == 1,
          "a TRANSFER whose not-established page has nothing live copies its established page and nothing else "
          "(tables %d, 0x%08x, copied %d, no leaf %ld, marks %ld->%ld)", ok, s, same, (long)A.PagingVirtualNoLeaf,
          (long)marks, (long)process_marks(&d));
}

/* T7: W mapped, then no longer resolving (its MAP still held): a FILL of it
 * cannot write its live piece, so nothing is written and W's owner marked. */
static void p8_virtual_unresolved_live(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    NTSTATUS s[2];
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_unresolved_live");
    ok = v_tables(x, y);
    model_add_allocation(w);
    s[0] = vidmm_map(&dev, w, 20200, 4, 0, NULL);
    memset(v_frame((uintptr_t)w, 0), 0xee, 16384u);
    model.allocation[model_allocation_index(w)] = NULL;       /* W does not resolve any more */
    marks = process_marks(&d);
    s[1] = v_fill(w, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    /* Point 2(a): a handle that no longer resolves has no stamp, and a stamp
     * of 0 matches nothing: the entry is not that handle's any more, so no
     * piece is live (row T7 has no case left; this is now T4). */
    CHECK(ok && all_success(s, 2) && model.frame_ops == 0u && p8_all(v_frame((uintptr_t)w, 0), 0xeeu) &&
              process_marks(&d) == marks && A.PagingVirtualUnresolved == 1 && A.PagingVirtualZeroMarked == 0 &&
              model.gpu_off_calls == 0u,
          "a FILL of a handle that no longer resolves matches no entry: nothing written, nobody marked "
          "(tables %d, 0x%08x 0x%08x, frame ops %u, marks %ld->%ld)", ok, s[0], s[1], model.frame_ops, (long)marks,
          (long)process_marks(&d));
}

/* T8: T6 with a device that names no process: the adapter goes dead. */
static void p8_virtual_zero_mark_no_owner(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    int ok;

    begin("C", "p8_virtual_zero_mark_no_owner");
    ok = v_tables(x, y);
    v_bytes(x, y);
    /* Nobody to mark: X's entries recorded no owner process at MAP (N3: the
     * owner is the process the device named at MAP, not read later). */
    for (ULONG i = 0u; i < A.ApertureMappingCount; i++)
        if (A.ApertureMappings[i].Allocation == x) A.ApertureMappings[i].OwnerProcess = NULL;
    s = v_transfer(x, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 16384u);
    CHECK(ok && NT_SUCCESS(s) && p8_all(v_frame((uintptr_t)x, 0), 0u) && v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) &&
              model.gpu_off_calls == 1u && A.G17GpuOff == 1,
          "a zero-and-mark with nobody to mark zeroes the live pieces and takes the adapter dead by the confirmed-off "
          "path (tables %d, 0x%08x, offs %u)", ok, s, model.gpu_off_calls);
}

/* T10: X's FILL done through its backing (leaf 0 names Y's frame), the
 * second piece's write failing once: that piece is zeroed, the rest has the
 * pattern, the write counted and X's owner marked. */
static void p8_virtual_backing_write_failure(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    uint8_t *f;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok, bytes = 1;

    begin("C", "p8_virtual_backing_write_failure");
    ok = v_tables(x, y);
    v_bytes(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    if (leaf != NULL) twin_set(leaf, 0, twin_get(leaf, 1));
    marks = process_marks(&d);
    model.frame_fail_at = 2u;
    s = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    f = v_frame((uintptr_t)x, 0);
    for (unsigned i = 0; i < 16384u; i++)
        if (f[i] != (i >= 4096u && i < 8192u ? 0u : 0x5au)) bytes = 0;
    CHECK(ok && leaf != NULL && NT_SUCCESS(s) && bytes && v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) &&
              process_marks(&d) > marks && A.PagingVirtualWriteFailures == 1 && A.PagingVirtualZeroMarked == 1,
          "a FILL through the backing whose write fails is never success with no mark: the piece is zeroed and the "
          "owner marked (tables %d, 0x%08x, bytes %d, writes failed %ld, marks %ld->%ld)", ok, s, bytes,
          (long)A.PagingVirtualWriteFailures, (long)marks, (long)process_marks(&d));
}

/* T11: requests refused before any byte. */
static void p8_virtual_malformed_refused(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_virtual_malformed_refused");
    ok = v_tables(x, y);
    v_bytes(x, y);
    /* Point 1 (T11a): what stays refused, on both backends. */
    s[0] = v_fill(y, UINT64_MAX - 100u, 16384u, 0x5a5a5a5au, U_LEAF_VA + 16384u);   /* the range overflows */
    s[1] = v_fill(y, 0, 16384u, 0x5a5a5a5au, 0);                  /* no destination */
    /* BuildPagingBuffer's boundary returns ALLOCATION_BUSY for every kept
     * failure; the internal status is the record's. */
    CHECK(ok && s[0] == STATUS_GRAPHICS_ALLOCATION_BUSY && s[1] == STATUS_GRAPHICS_ALLOCATION_BUSY &&
              A.PagingFailureStatus == STATUS_INVALID_ADDRESS && model.frame_ops == 0u &&
              v_untouched(v_frame((uintptr_t)y, 0), 0, 16384),
          "a malformed request is refused before any byte (tables %d, 0x%08x 0x%08x, internal 0x%08lx)", ok, s[0], s[1],
          (unsigned long)A.PagingFailureStatus);
}

/* Point 1 (T11b): a range past the allocation's size is not refused on G17;
 * the pieces past its ledger entries are simply not live. The allocation is
 * 32 KiB; the FILL covers its second group and 16 KiB past it. */
static void p8_virtual_range_past_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    int ok;

    begin("C", "p8_virtual_range_past_allocation");
    ok = v_tables(x, y);
    v_bytes(x, y);
    model.plan_size = 32768u;
    s = v_fill(y, 16384u, 32768u, 0x5a5a5a5au, U_LEAF_VA + 32768u);
    CHECK(ok && NT_SUCCESS(s) && p8_all(v_frame((uintptr_t)y, 4), 0x5au) && v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) &&
              A.PagingVirtualPastAllocation == 1 && model.gpu_off_calls == 0u,
          "a FILL past the allocation's size is done on its live part, never refused (tables %d, 0x%08x, past %ld)",
          ok, s, (long)A.PagingVirtualPastAllocation);
}

/* Point 1 (T11c): addresses out of the allocation offset's 16 KiB phase: the
 * leaves are not used for the op, and the plan works from the backing. A
 * FILL of Y's bytes 8-23 named at a VA whose in-page offset is 0 is done
 * through Y's own pages; a TRANSFER so named cannot be done (its source is
 * not used), so Y's live bytes of the range are zeroed and Y's owner marked. */
static void p8_virtual_phase_mismatch(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    uint8_t *fy1;
    NTSTATUS s[2];
    ULONG d = 0;
    LONG marks;
    int ok, bytes = 1;

    begin("C", "p8_virtual_phase_mismatch");
    ok = v_tables(x, y);
    v_bytes(x, y);
    fy1 = v_frame((uintptr_t)y, 0);
    s[0] = v_fill(y, 8u, 16u, 0x5a5a5a5au, U_LEAF_VA + 16384u);
    for (unsigned i = 0; i < 16384u; i++)
        if (fy1[i] != (i >= 8u && i < 24u ? 0x5au : 0xeeu)) bytes = 0;
    marks = process_marks(&d);
    s[1] = v_transfer(y, 8u, 16u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
    for (unsigned i = 8u; i < 24u; i++) if (fy1[i] != 0u) bytes = 0;
    CHECK(ok && all_success(s, 2) && bytes && A.PagingVirtualPhaseMismatch == 2 && process_marks(&d) > marks &&
              A.PagingVirtualNoLeaf == 0,
          "an op out of the 16 KiB phase never uses its leaves: a FILL is done through the backing, a TRANSFER is "
          "zero-and-mark, never refused (tables %d, 0x%08x 0x%08x, bytes %d, phase %ld)", ok, s[0], s[1], bytes,
          (long)A.PagingVirtualPhaseMismatch);
}

/* Point 1, the legacy backend: the three keep their old refusals. */
static void p8_virtual_legacy_point1_refusals(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s[3];
    LONG status[3];
    int ok;

    begin("C", "p8_virtual_legacy_point1_refusals");
    ok = v_tables(x, y);
    v_bytes(x, y);
    {
        NTSTATUS m = vidmm_map(&dev, y, 20108, 4, 8, NULL);
        u_ptes_aperture(20108);
        if (m == 0) (void)vidmm_update(0, 0x0u, 12u, 4u, U_LEAF_VA + 3u * 16384u, y, &proc, vidmm_table_page, 0);
    }
    p8_legacy();
    s[0] = v_fill(y, 8u, 16u, 0x5a5a5a5au, U_LEAF_VA + 16384u);                 /* out of phase */
    status[0] = A.PagingFailureStatus;
    s[1] = v_transfer(y, 0, 32768u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);   /* a chunk writes another's source */
    status[1] = A.PagingFailureStatus;
    model.plan_size = 32768u;
    s[2] = v_fill(y, 16384u, 32768u, 0x5a5a5a5au, U_LEAF_VA + 32768u);          /* past the allocation */
    status[2] = A.PagingFailureStatus;
    CHECK(ok && !NT_SUCCESS(s[0]) && !NT_SUCCESS(s[1]) && !NT_SUCCESS(s[2]) && status[0] == STATUS_INVALID_ADDRESS &&
              status[1] == STATUS_NOT_SUPPORTED && status[2] == STATUS_INVALID_ADDRESS && model.frame_ops == 0u,
          "on the legacy backend the phase, the overlap and the range past the allocation stay refused (tables %d, "
          "internal 0x%08lx 0x%08lx 0x%08lx)", ok, (unsigned long)status[0], (unsigned long)status[1],
          (unsigned long)status[2]);
}

/* T13 (the review's HIGH): on the legacy backend the ownership check stays:
 * leaf 0 names Y's frame, a fill of X writes no byte and succeeds, as the
 * left path always did. */
static void p8_virtual_legacy_not_owned(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    NTSTATUS s;
    int ok;

    begin("C", "p8_virtual_legacy_not_owned");
    ok = v_tables(x, y);
    v_bytes(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    if (leaf != NULL) twin_set(leaf, 0, twin_get(leaf, 1));
    p8_legacy();
    s = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
    CHECK(ok && leaf != NULL && s == STATUS_SUCCESS && model.frame_ops == 0u &&
              v_untouched(v_frame((uintptr_t)y, 0), 0, 16384) && p8_x_intact(v_frame((uintptr_t)x, 0)) &&
              model.gpu_off_calls == 0u,
          "on the legacy backend a frame another allocation maps stops the op: no byte, success (tables %d, 0x%08x, "
          "frame ops %u, Y untouched %d, internal 0x%08lx detail %ld)", ok, s, model.frame_ops,
          v_untouched(v_frame((uintptr_t)y, 0), 0, 16384), (unsigned long)A.PagingFailureStatus,
          (long)A.PagingFailureDetail);
}

/* T14: on the legacy backend a chunk that fails returns its status, as
 * before (no window there). */
static void p8_virtual_legacy_chunk_failure(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;
    int ok;

    begin("C", "p8_virtual_legacy_chunk_failure");
    ok = v_tables(x, y);
    v_bytes(x, y);
    p8_legacy();
    marks = process_marks(&d);
    model.frame_fail_at = 2u;
    s = v_fill(y, 0, 32768u, 0x5a5a5a5au, U_LEAF_VA + 16384u);
    CHECK(ok && !NT_SUCCESS(s) && A.PagingFailureStatus == STATUS_INSUFFICIENT_RESOURCES &&
              p8_all(v_frame((uintptr_t)y, 0), 0x5au) && v_untouched(v_frame((uintptr_t)y, 4), 0, 16384) &&
              process_marks(&d) == marks && model.gpu_off_calls == 0u,
          "on the legacy backend a failing chunk returns its status, as before (tables %d, 0x%08x, internal 0x%08lx, "
          "first 0x%02x)", ok, s, (unsigned long)A.PagingFailureStatus, v_frame((uintptr_t)y, 0)[0]);
}

/* Ruling 2 (T6's premise): a side not established is counted by side and
 * by what maps its frame. Six ops, one per kind: a FILL of X through leaf 0
 * and a TRANSFER of Y from leaf 1 to leaf 2, each with the leaf made to name
 * a frame Y (or X) maps, one an allocationless MAP holds, and one nobody
 * maps. The outcomes are the table's; only the counts are new. */
static uint64_t p8_entry_naming(uint64_t entry, uint64_t physical)
{
    return (entry & ~U_FRAME_MASK) | (physical & U_FRAME_MASK);
}

static void p8_virtual_not_owned_by_side_and_mapper(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    PFN_NUMBER pfns[4];
    uint64_t e0, e1, frame[3];
    NTSTATUS s[7];
    LONG by[6];
    int ok, kinds = 1;

    begin("C", "p8_virtual_not_owned_by_side_and_mapper");
    ok = v_tables(x, y);
    v_bytes(x, y);
    for (unsigned i = 0; i < 4u; i++) pfns[i] = (PFN_NUMBER)((U_P4_PA >> PAGE_SHIFT) + i);
    s[0] = vidmm_map(NULL, NULL, 41000, 4, 0, pfns);          /* VidMm's own allocationless mapping */
    leaf = twin_of(U_LEAF_PA, &proc);
    e0 = leaf != NULL ? twin_get(leaf, 0) : 0u;
    e1 = leaf != NULL ? twin_get(leaf, 1) : 0u;
    frame[1] = U_P4_PA;
    frame[2] = UINT64_C(0x7f000000);                          /* nobody maps it */
    /* The destination: X's fill through leaf 0. */
    frame[0] = e1;                                            /* Y's first frame */
    for (unsigned k = 0; k < 3u && leaf != NULL; k++) {
        twin_set(leaf, 0, p8_entry_naming(e0, frame[k]));
        s[1 + k] = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA);
        for (unsigned j = 0; j < 6u; j++) by[j] = A.PagingVirtualNotOwnedBy[j];
        for (unsigned j = 0; j < 6u; j++) if (by[j] != (j <= k ? 1 : 0)) kinds = 0;
    }
    if (leaf != NULL) twin_set(leaf, 0, e0);
    /* The source: Y's transfer from leaf 1 onto leaf 2. */
    frame[0] = e0;                                            /* X's frame */
    for (unsigned k = 0; k < 3u && leaf != NULL; k++) {
        twin_set(leaf, 1, p8_entry_naming(e1, frame[k]));
        s[4 + k] = v_transfer(y, 0, 16384u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
        for (unsigned j = 0; j < 6u; j++) by[j] = A.PagingVirtualNotOwnedBy[j];
        for (unsigned j = 0; j < 6u; j++) if (by[j] != (j < 3u || j <= 3u + k ? 1 : 0)) kinds = 0;
    }
    CHECK(ok && leaf != NULL && all_success(s, 7) && kinds,
          "a side not established is counted by side and by what maps its frame (tables %d, by %ld %ld %ld / %ld %ld "
          "%ld)", ok, (long)A.PagingVirtualNotOwnedBy[0], (long)A.PagingVirtualNotOwnedBy[1],
          (long)A.PagingVirtualNotOwnedBy[2], (long)A.PagingVirtualNotOwnedBy[3], (long)A.PagingVirtualNotOwnedBy[4],
          (long)A.PagingVirtualNotOwnedBy[5]);
}

/* U1: the paging process's construction shape naming its table page
 * (u_page4) by aperture offset: the page mapped allocationless at 41000. */
static void p8_initial_pte_segment_one(void)
{
    PFN_NUMBER pfns[4];
    PAGXW_PAGE_TABLE_SHADOW leaf, child;
    NTSTATUS s[2];

    begin("B", "p8_initial_pte_segment_one");
    for (unsigned i = 0; i < 4u; i++) pfns[i] = (PFN_NUMBER)((U_P4_PA >> PAGE_SHIFT) + i);
    memset(u_page4, 0, sizeof(u_page4));
    memset(u_page5, 0, sizeof(u_page5));
    model_add_cpu_page(u_page4, U_P4_PA);
    model_add_cpu_page(u_page5, U_P5_PA);
    s[0] = vidmm_map(NULL, NULL, 41000, 4, 0, pfns);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(1, (uint64_t)41000u << PAGE_SHIFT);          /* segment 1: the aperture */
    s[1] = vidmm_update(0, 0x2u, 0, 1u, U_LEAF_VA + (UINT64_C(256) << 20), NULL, NULL, u_page5, 0);
    leaf = twin_of(U_P5_PA, NULL);
    child = twin_of(U_P4_PA, NULL);
    CHECK(all_success(s, 2) && leaf != NULL && child != NULL && (twin_get(leaf, 0) & 1u) != 0u &&
              (twin_get(leaf, 0) & U_FRAME_MASK) == ((uint64_t)child->HardwarePhysicalAddress.QuadPart & U_FRAME_MASK),
          "the construction shape naming its table page by aperture offset (segment 1) is normalized and admitted "
          "(0x%08x 0x%08x, entry 0x%llx)", s[0], s[1], leaf ? (unsigned long long)twin_get(leaf, 0) : 0ull);
}

/* U2: a system-process leaf UPDATE past the VA range. */
static void p8_system_va_one_exit(void)
{
    NTSTATUS s;
    unsigned journal;

    begin("C", "p8_system_va_one_exit");
    memset(u_page5, 0, sizeof(u_page5));
    model_add_cpu_page(u_page5, U_P5_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    journal = model.journal;
    s = vidmm_update(0, 0x0u, 0, 4u, UINT64_C(1) << 43, NULL, NULL, u_page5, 0);
    /* The coordinator's ruling 1: the paging process's one exit takes no
     * GPU off; the VIRTUAL plan decides at the point content is at stake. */
    CHECK(NT_SUCCESS(s) && A.PagingNotEstablished[2] == 1 && A.PagingSystemNotEstablished == 1 &&
              twin_of(U_P5_PA, NULL) != NULL &&
              model.gpu_off_calls == 0u && A.G17GpuOff == 0 && A.PagingFailureLatched == 1 && model.journal > journal,
          "a system-process UPDATE refused VA takes the one exit: success, counted by its class, latched and "
          "journalled, and no GPU off (0x%08x, VA class %ld, paging holes %ld, offs %u)", s,
          (long)A.PagingNotEstablished[2], (long)A.PagingSystemNotEstablished, model.gpu_off_calls);
}

/* The review of ruling 1 (MEDIUM): the no-off exit only where the
 * invalidation was placed. With no transaction to be had, nothing can be
 * written, so the paging process's old entries would stay live: the GPU
 * off, as before the ruling. */
static void p8_system_one_exit_not_placed(void)
{
    NTSTATUS s;

    begin("C", "p8_system_one_exit_not_placed");
    memset(u_page5, 0, sizeof(u_page5));
    model_add_cpu_page(u_page5, U_P5_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    A.PageTableTransactionInUse = 1;                          /* no twin can be prepared */
    s = vidmm_update(0, 0x0u, 0, 4u, UINT64_C(1) << 43, NULL, NULL, u_page5, 0);
    A.PageTableTransactionInUse = 0;
    CHECK(NT_SUCCESS(s) && A.PagingNotEstablished[2] == 1 && A.PagingSystemNotEstablished == 0 &&
              twin_of(U_P5_PA, NULL) == NULL && model.gpu_off_calls == 1u && A.G17GpuOff == 1,
          "a paging-process one exit whose invalidation cannot be placed takes the GPU off (0x%08x, paging holes %ld, "
          "offs %u)", s, (long)A.PagingSystemNotEstablished, model.gpu_off_calls);
}

/* U2b (ruling 1): the same refusal for a system-flagged process: no GPU off,
 * and no mark (the mark refuses nothing there). */
static void p8_system_flagged_one_exit(void)
{
    NTSTATUS s;
    ULONG d = 0;
    LONG marks;

    begin("C", "p8_system_flagged_one_exit");
    A.ProcessList = &proc;
    two_processes();
    procA.Flags |= AGXW_PROCESS_FLAG_SYSTEM;
    memset(u_page5, 0, sizeof(u_page5));
    model_add_cpu_page(u_page5, U_P5_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    marks = process_marks_of(&procA, &d);
    s = vidmm_update(0, 0x0u, 0, 4u, UINT64_C(1) << 43, NULL, &procA, u_page5, 0);
    CHECK(NT_SUCCESS(s) && A.PagingNotEstablished[2] == 1 && A.PagingSystemNotEstablished == 1 &&
              model.gpu_off_calls == 0u && A.G17GpuOff == 0 && process_marks_of(&procA, &d) == marks,
          "a system-flagged process's refused UPDATE takes the one exit with no GPU off and no mark (0x%08x, VA class "
          "%ld, offs %u)", s, (long)A.PagingNotEstablished[2], model.gpu_off_calls);
}

/* Ruling 1's other reader: COPY walks the paging process's tables to find
 * both page tables. After a paging-process one exit wrote a hole, a range
 * that finds no twin leaves a client's table stale: the GPU off, there. */
static void p8_copy_after_paging_hole(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, t = (HANDLE)0x1305;
    DXGK_BUILDPAGINGBUFFER_COPY_RANGE r[1];
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_copy_after_paging_hole");
    ok = c_tables(x, y, t);
    memset(u_page8, 0, sizeof(u_page8));
    model_add_cpu_page(u_page8, U_P8_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    s[0] = vidmm_update(0, 0x0u, 0, 4u, UINT64_C(1) << 43, NULL, NULL, u_page8, 0);   /* the hole */
    memset(r, 0, sizeof(r));
    r[0].NumPageTableEntries = 4u;
    r[0].SrcPageTableAddress = C_VS;
    r[0].DstPageTableAddress = U_LEAF_VA + 20u * 16384u;      /* the paging process maps nothing there */
    s[1] = c_copy(r, 1u);
    CHECK(ok && all_success(s, 2) && A.PagingSystemNotEstablished == 1 && A.PagingCopyRangesSkipped == 1 &&
              model.gpu_off_calls == 1u && A.G17GpuOff == 1 && A.PagingCopyHoleGpuOffs == 1,
          "after a paging-process hole, a COPY range that finds no twin takes the GPU off (tables %d, 0x%08x 0x%08x, "
          "skipped %ld, offs %u)", ok, s[0], s[1], (long)A.PagingCopyRangesSkipped, model.gpu_off_calls);
}

/* The review of ruling 1: a COPY range skipped for its shape (both twins
 * found through live paging-process leaves, a 4 KiB-unit range that is not
 * whole 16 KiB entries) has nothing to do with a hole: no GPU off. */
static void p8_copy_shape_skip_after_hole(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, t = (HANDLE)0x1305;
    DXGK_BUILDPAGINGBUFFER_COPY_RANGE r[1];
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_copy_shape_skip_after_hole");
    ok = c_tables(x, y, t);
    memset(u_page8, 0, sizeof(u_page8));
    model_add_cpu_page(u_page8, U_P8_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    s[0] = vidmm_update(0, 0x0u, 0, 4u, UINT64_C(1) << 43, NULL, NULL, u_page8, 0);   /* the hole */
    memset(r, 0, sizeof(r));
    r[0].NumPageTableEntries = 3u;                            /* not whole 16 KiB entries */
    r[0].SrcPageTableAddress = C_VS;
    r[0].DstPageTableAddress = C_VD;
    s[1] = c_copy(r, 1u);
    CHECK(ok && all_success(s, 2) && A.PagingSystemNotEstablished == 1 && A.PagingCopyRangesSkipped == 1 &&
              model.gpu_off_calls == 0u && A.PagingCopyHoleGpuOffs == 0,
          "after a paging-process hole, a COPY range skipped for its shape takes no GPU off (tables %d, 0x%08x "
          "0x%08x, skipped %ld, offs %u)", ok, s[0], s[1], (long)A.PagingCopyRangesSkipped, model.gpu_off_calls);
}

/* U3: a client directory entry naming page 0 (detail 186). */
static void p8_directory_refusal_one_exit(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW dir;
    NTSTATUS s;
    ULONG d = 0;
    LONG before;
    int ok;

    begin("C", "p8_directory_refusal_one_exit");
    ok = v_tables(x, y);
    dir = twin_of(U_DIR_PA, &proc);
    before = process_marks(&d);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(0, 0);
    s = vidmm_update(1, 0x0u, 7u, 1u, 0, NULL, &proc, vidmm_table_page3, 0);
    CHECK(ok && dir != NULL && NT_SUCCESS(s) && twin_get(dir, 7) == 0u && page_get(vidmm_table_page3, 7) == 0u &&
              A.PagingNotEstablished[4] == 1 && process_marks(&d) > before && model.gpu_off_calls == 0u,
          "a directory-level refusal of a client takes the one exit: success, the entry invalid in the twin and in "
          "VidMm's page, counted by its class, the process marked (tables %d, 0x%08x, table class %ld, marks %ld->%ld)",
          ok, s, (long)A.PagingNotEstablished[4], (long)before, (long)process_marks(&d));
}

/* The census: VIRTUAL_TRANSFER and VIRTUAL_FILL counted by their own
 * operation, every other unexpected code as before, and the census pending
 * for the end-of-boot evidence. */
static void p8_census_virtual_ops(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    DXGKARG_BUILDPAGINGBUFFER a;
    NTSTATUS s[3];
    LONG other;
    int ok;

    begin("C", "p8_census_virtual_ops");
    ok = v_tables(x, y);
    other = A.VaDiagOpOtherCount;
    s[0] = v_transfer(y, 0, 16384u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
    s[1] = v_fill(y, 0, 16384u, 0u, U_LEAF_VA + 16384u);
    s[2] = v_fill(y, 0, 16384u, 0u, U_LEAF_VA + 16384u);
    memset(&a, 0, sizeof(a));
    a.Operation = DXGK_OPERATION_DISCARD_CONTENT;
    (void)paging(&a);
    CHECK(ok && all_success(s, 3) && A.VaDiagOpVirtualTransferCount == 1 && A.VaDiagOpVirtualFillCount == 2 &&
              A.VaDiagOpOtherCount == other + 1 && A.VaDiagOpOtherLastCode == (LONG)DXGK_OPERATION_DISCARD_CONTENT &&
              (A.PagingEvidencePending & AGXW_PAGING_EVIDENCE_CENSUS) != 0,
          "the census counts VIRTUAL_TRANSFER and VIRTUAL_FILL by their own operation and keeps the others, and the "
          "census is pending for the evidence (tables %d, transfer %ld, fill %ld, other %ld->%ld last %ld, pending "
          "0x%lx)", ok, (long)A.VaDiagOpVirtualTransferCount, (long)A.VaDiagOpVirtualFillCount, (long)other,
          (long)A.VaDiagOpOtherCount, (long)A.VaDiagOpOtherLastCode, (unsigned long)A.PagingEvidencePending);
}

/* The SetRoot helper (FAILURE-MODES-178-paging.md, S1-S8). The paging
 * process's tables of v_tables: proc's root twin, its entry r valid. */
static PAGXW_PAGE_TABLE_SHADOW p8_root(ULONG *r)
{
    const struct ntasi_agx_uat_params *u = &AgxwHardwareProfile(&A)->uat;
    *r = ntasi_agx_uat_index(u, U_LEAF_VA, 1);
    return twin_of(U_P6_PA, &proc);
}

/* S1, S2, S5, S6, S7: entries F to the last of proc's root, all valid, with
 * a COPY mark on F; the helper from F. */
static void p8_root_invalidate_from(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    const ULONG entries = (ULONG)agxw_page_table_entry_count(2u);
    PAGXW_PAGE_TABLE_SHADOW root;
    uint64_t pointer, generation = 0u, bloom = 0u, vidmm[64];
    ULONG r = 0u, first, valid = 99u, i, d = 0u;
    LONG marks;
    unsigned journal, notes, tlbi;
    BOOLEAN done;
    int ok, kept = 1, cleared = 1, untouched = 1;

    begin("C", "p8_root_invalidate_from");
    ok = v_tables(x, y);
    root = p8_root(&r);
    pointer = root != NULL ? twin_get(root, r) : 0u;
    first = r + 1u < entries ? r + 1u : r;
    for (i = first; root != NULL && i < entries; i++) twin_set(root, i, pointer);
    if (root != NULL) {
        AgxwCopyMarkSetLocked(&A, root, first);
        generation = root->Generation;
        bloom = root->LeafFrameBloom;
    }
    for (i = 0u; i < entries && i < 64u; i++) vidmm[i] = page_get(u_page6, i);
    marks = process_marks(&d);
    journal = model.journal; notes = model.g17_flush_notes; tlbi = model.tlbi;
    done = root != NULL &&
           AgxwRootTwinInvalidateFromLocked(&A, (uint64_t)root->HardwarePhysicalAddress.QuadPart, &proc, first, &valid);
    for (i = first; root != NULL && i < entries; i++) if (twin_get(root, i) != 0u) cleared = 0;
    for (i = 0u; root != NULL && i < first; i++) if (i == r && twin_get(root, i) != pointer) kept = 0;
    for (i = 0u; i < entries && i < 64u; i++) if (page_get(u_page6, i) != vidmm[i]) untouched = 0;
    CHECK(ok && root != NULL && (pointer & 1u) != 0u && done && valid == entries - first && cleared && kept &&
              untouched && root->CopyMarkCount == 0u && A.PagingCopyMarkedTwins == 0 && root->Generation == generation &&
              root->LeafFrameBloom == bloom && process_marks(&d) == marks && model.journal == journal &&
              model.g17_flush_notes == notes && model.tlbi == tlbi && A.PagingPoisoned == 0 && model.gpu_off_calls == 0u,
          "the helper writes the process's root entries from F to the last invalid in the twin only, keeps those "
          "below F, counts the valid ones, clears their COPY marks, and marks, flushes and journals nothing (tables "
          "%d, done %d, valid %lu of %lu, cleared %d, kept %d, VidMm's page untouched %d, marks %lu)", ok, done,
          (unsigned long)valid, (unsigned long)(entries - first), cleared, kept, untouched,
          root != NULL ? (unsigned long)root->CopyMarkCount : 99ul);
}

/* S8: FirstEntry 0 (NumEntries 0) writes every entry invalid; one past the
 * last writes nothing and succeeds. */
static void p8_root_invalidate_all_and_past_end(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    const ULONG entries = (ULONG)agxw_page_table_entry_count(2u);
    PAGXW_PAGE_TABLE_SHADOW root;
    uint64_t pointer;
    ULONG r = 0u, valid[2] = {99u, 99u}, i;
    BOOLEAN done[2];
    int ok, cleared = 1;

    begin("C", "p8_root_invalidate_all_and_past_end");
    ok = v_tables(x, y);
    root = p8_root(&r);
    pointer = root != NULL ? twin_get(root, r) : 0u;
    done[0] = root != NULL &&
              AgxwRootTwinInvalidateFromLocked(&A, (uint64_t)root->HardwarePhysicalAddress.QuadPart, &proc, entries,
                                               &valid[0]);
    ok = ok && root != NULL && twin_get(root, r) == pointer;
    done[1] = root != NULL &&
              AgxwRootTwinInvalidateFromLocked(&A, (uint64_t)root->HardwarePhysicalAddress.QuadPart, &proc, 0u,
                                               &valid[1]);
    for (i = 0u; root != NULL && i < entries; i++) if (twin_get(root, i) != 0u) cleared = 0;
    CHECK(ok && (pointer & 1u) != 0u && done[0] && valid[0] == 0u && done[1] && valid[1] == 1u && cleared &&
              page_get(u_page6, r) != 0u,
          "past the last entry the helper writes nothing; from entry 0 it writes the whole root invalid in the twin "
          "(tables %d, %d/%lu, %d/%lu, cleared %d)", ok, done[0], (unsigned long)valid[0], done[1],
          (unsigned long)valid[1], cleared);
}

/* S3: never a twin that is not OwnerProcess's own root. */
static void p8_root_invalidate_not_its_root(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW root, leaf;
    uint64_t pointer, entry0;
    ULONG r = 0u, valid[3] = {99u, 99u, 99u};
    BOOLEAN done[3];
    int ok;

    begin("C", "p8_root_invalidate_not_its_root");
    ok = v_tables(x, y);
    two_processes();
    root = p8_root(&r);
    leaf = twin_of(U_LEAF_PA, &proc);
    pointer = root != NULL ? twin_get(root, r) : 0u;
    entry0 = leaf != NULL ? twin_get(leaf, 0) : 0u;
    done[0] = root != NULL &&
              AgxwRootTwinInvalidateFromLocked(&A, (uint64_t)root->HardwarePhysicalAddress.QuadPart, &procA, 0u,
                                               &valid[0]);
    done[1] = leaf != NULL &&
              AgxwRootTwinInvalidateFromLocked(&A, (uint64_t)leaf->HardwarePhysicalAddress.QuadPart, &proc, 0u,
                                               &valid[1]);
    done[2] = AgxwRootTwinInvalidateFromLocked(&A, UINT64_C(0x7fff0000), &proc, 0u, &valid[2]);
    CHECK(ok && root != NULL && leaf != NULL && (pointer & 1u) != 0u && (entry0 & 1u) != 0u && !done[0] &&
              !done[1] && !done[2] && valid[0] == 0u && valid[1] == 0u && valid[2] == 0u &&
              twin_get(root, r) == pointer && twin_get(leaf, 0) == entry0,
          "another process's root, the process's own leaf and an address no twin has are never written (tables %d, "
          "%d %d %d)", ok, done[0], done[1], done[2]);
}

/* S4: never a twin under an open page-table transaction. */
static void p8_root_invalidate_transaction_open(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW root;
    uint64_t pointer;
    ULONG r = 0u, valid = 99u;
    BOOLEAN done;
    int ok;

    begin("C", "p8_root_invalidate_transaction_open");
    ok = v_tables(x, y);
    root = p8_root(&r);
    pointer = root != NULL ? twin_get(root, r) : 0u;
    A.PageTableTransactionInUse = 1;
    done = root != NULL &&
           AgxwRootTwinInvalidateFromLocked(&A, (uint64_t)root->HardwarePhysicalAddress.QuadPart, &proc, 0u, &valid);
    A.PageTableTransactionInUse = 0;
    CHECK(ok && root != NULL && (pointer & 1u) != 0u && !done && valid == 0u && twin_get(root, r) == pointer,
          "with a page-table transaction open the helper writes nothing (tables %d, done %d)", ok, done);
}

/* Point 2 (a boot 178 finding, red until the coordinator rules): nothing
 * ends a ledger entry when its allocation is destroyed. Only MAP and UNMAP
 * write the ledger (Paging.c AgxwApertureOperationLocked); DestroyAllocation
 * (AgxwDestroyAllocationSingle, Memory.c) never touches ApertureMappings and
 * frees the allocation. An allocation destroyed while VidMm still held its
 * MAP leaves a live entry naming its handle, and a new allocation at the
 * recycled address (the same handle) matches it in the piece lookup and in
 * the owned-parts marking. Here: X destroyed with its MAP at 20000 held, a
 * new allocation at X's address mapped at 20200 on new pages, and a FILL of
 * it through an address with no leaf (done through its backing). Wanted: no
 * byte in the old pages, which are not the new allocation's. */
/* A new allocation at a destroyed one's address: the same handle, a new
 * stamp (the model's CreateGeneration). */
static void p8_recreate(HANDLE h)
{
    int i = model_allocation_index(h);

    if (i < 0) return;
    model.allocation[i] = NULL;
    model.cpu_revoked[i] = FALSE;
    model_add_allocation(h);
}

static void p8_ledger_outlives_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    const uintptr_t fresh = 0x1309;                          /* the new allocation's own pages */
    PFN_NUMBER pfns[4];
    uint8_t old[16384];
    NTSTATUS s[3];
    int ok, kept[2];

    begin("C", "p8_ledger_outlives_allocation");
    ok = v_tables(x, y);
    v_bytes(x, y);
    memcpy(old, v_frame((uintptr_t)x, 0), sizeof(old));
    p8_recreate(x);                                           /* X destroyed with its MAP at 20000 held */
    for (unsigned i = 0; i < 4u; i++) pfns[i] = backing_pfn(fresh, i);
    s[0] = vidmm_map(&dev, x, 20200, 4, 0, pfns);             /* the new allocation's own MAP */
    s[1] = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA + 3u * 16384u);
    kept[0] = memcmp(old, v_frame((uintptr_t)x, 0), sizeof(old)) == 0;
    s[2] = v_transfer(x, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 3u * 16384u);   /* from the old frame's leaf */
    kept[1] = memcmp(old, v_frame((uintptr_t)x, 0), sizeof(old)) == 0;
    CHECK(ok && all_success(s, 3) && kept[0] && kept[1] && A.PagingLedgerStampMismatches != 0,
          "a ledger entry of a destroyed allocation is never matched by a new allocation at its address: neither a "
          "FILL nor a TRANSFER of it reaches the old pages (tables %d, 0x%08x 0x%08x 0x%08x, old pages kept %d %d, "
          "mismatches %ld)", ok, s[0], s[1], s[2], kept[0], kept[1], (long)A.PagingLedgerStampMismatches);
}

static int p8_live_entry_for(HANDLE h, SIZE_T first);

/* Point 2(a), rebind: VidMm's MAP of a new allocation at the same handle,
 * range and pages as a destroyed one's live entry is not a replay of it. */
static void p8_ledger_replay_new_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_ledger_replay_new_allocation");
    ok = v_tables(x, y);
    s[0] = vidmm_map(&dev, x, 20000, 4, 0, NULL);             /* an exact replay: answered */
    p8_recreate(x);
    s[1] = vidmm_map(&dev, x, 20000, 4, 0, NULL);             /* the new allocation: not the old one's replay */
    /* N2: the dead entry is unmapped first by the UNMAP path, then the MAP
     * is planned anew: a new entry with the new stamp, never the old one
     * answered as a replay. */
    CHECK(ok && s[0] == 0 && NT_SUCCESS(s[1]) && p8_live_entry_for(x, 20000) && A.PagingMapDeadEntriesUnmapped == 1,
          "a MAP by a new allocation at a destroyed one's handle is never answered as that entry's replay: the dead "
          "entry is unmapped first and the MAP is new (tables %d, 0x%08x 0x%08x, dead unmapped %ld)", ok, s[0], s[1],
          (long)A.PagingMapDeadEntriesUnmapped);
}

/* P2: an allocation's memory freed. The real handle then names freed pool:
 * AgxwAllocationValid fails, so the plan, the stamp and the owner checks do
 * not resolve it. */
static void p8_free(HANDLE h)
{
    int i = model_allocation_index(h);

    if (i >= 0) model.allocation[i] = NULL;
}

/* P1 as ruled: DestroyAllocation's only ledger work, the count, as Memory.c
 * calls it (DeviceLock held, before the memory is freed). */
static void p8_destroy_note(HANDLE h)
{
    AgxwPagingLock(&A);
    AgxwApertureNoteDestroyedAllocationLocked(&A, AgxwAllocationStampLocked(&A, h));
    AgxwPagingUnlock(&A);
}

/* A live entry with exactly this stamp exists. */
static int p8_live_entry_with_stamp(uint64_t stamp)
{
    for (ULONG i = 0u; i < A.ApertureMappingCount; i++)
        if (A.ApertureMappings[i].InUse && !A.ApertureMappings[i].Dummy && A.ApertureMappings[i].AllocationStamp == stamp)
            return 1;
    return 0;
}

/* P1 (the coordinator's ruling): a destroy with the MAP held never fails and
 * never unmaps. The entry stays live with a stamp no allocation has any
 * more, counted and journalled; a new allocation at the recycled address
 * matches it in no lookup, and its FILL and TRANSFER write no byte to the
 * old pages. */
static void p8_destroy_counts_only(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    const uintptr_t fresh = 0x1309;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    PFN_NUMBER pfns[4];
    uint8_t old[16384];
    uint64_t stamp, entry0;
    LONG revoked;
    unsigned journal;
    NTSTATUS s[3];
    int ok, kept;

    begin("C", "p8_destroy_counts_only");
    ok = v_tables(x, y);
    v_bytes(x, y);
    memcpy(old, v_frame((uintptr_t)x, 0), sizeof(old));
    leaf = twin_of(U_LEAF_PA, &proc);
    entry0 = leaf != NULL ? twin_get(leaf, 0) : 0u;
    stamp = AgxwAllocationStampLocked(&A, x);
    revoked = A.PagingRevokedLeaves;
    journal = model.journal;
    p8_destroy_note(x);
    p8_free(x);
    ok = ok && p8_live_entry_with_stamp(stamp) && leaf != NULL && twin_get(leaf, 0) == entry0 &&
         A.PagingRevokedLeaves == revoked && A.PagingDestroyedMappedEntries == 1 &&
         A.PagingDestroyedMappedPages == 4 && model.journal == journal + 1u;
    model_add_allocation(x);                                  /* a new allocation at the recycled address */
    for (unsigned i = 0; i < 4u; i++) pfns[i] = backing_pfn(fresh, i);
    s[0] = vidmm_map(&dev, x, 20200, 4, 0, pfns);
    s[1] = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA + 3u * 16384u);
    s[2] = v_transfer(x, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 3u * 16384u);
    kept = memcmp(old, v_frame((uintptr_t)x, 0), sizeof(old)) == 0;
    CHECK(ok && all_success(s, 3) && kept && p8_live_entry_with_stamp(stamp) && A.PagingLedgerStampMismatches != 0,
          "a destroy with the MAP held never unmaps: the entry stays live with a dead stamp, counted and "
          "journalled, and a new allocation at the address reaches no old page (tables %d, 0x%08x 0x%08x 0x%08x, "
          "kept %d, entries %ld pages %ld)", ok, s[0], s[1], s[2], kept, (long)A.PagingDestroyedMappedEntries,
          (long)A.PagingDestroyedMappedPages);
}

/* P2 (the coordinator's ruling): an UNMAP is governed by its range, never
 * refused for the handles it names. After a destroy with the MAP held and
 * the memory freed, VidMm's UNMAP of the range with the freed handle, with
 * NULL, or with another live allocation's handle revokes what is live in it
 * and succeeds, the mismatch counted; a second UNMAP does nothing more. */
static void p8_unmap_handle_case(const char *name, int which)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    uint64_t stamp;
    LONG revoked[2];
    NTSTATUS s[2];
    int ok;

    begin("C", name);
    ok = v_tables(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    stamp = AgxwAllocationStampLocked(&A, x);
    if (which == 0) {
        p8_destroy_note(x);
        p8_free(x);
    }
    revoked[0] = A.PagingRevokedLeaves;
    s[0] = vidmm_unmap(&dev, which == 0 ? x : which == 1 ? NULL : y, 20000, 4);
    revoked[1] = A.PagingRevokedLeaves;
    s[1] = vidmm_unmap(&dev, which == 0 ? x : which == 1 ? NULL : y, 20000, 4);   /* again: nothing more */
    CHECK(ok && leaf != NULL && all_success(s, 2) && !p8_live_entry_with_stamp(stamp) && twin_get(leaf, 0) == 0u &&
              revoked[1] > revoked[0] && A.PagingRevokedLeaves == revoked[1] && A.PagingUnmapHandleMismatches >= 1,
          "an UNMAP of a live range is never refused for its handle: what is live is revoked, success, the mismatch "
          "counted, and a second UNMAP does nothing more (tables %d, 0x%08x 0x%08x, mismatches %ld, revoked %ld->%ld)",
          ok, s[0], s[1], (long)A.PagingUnmapHandleMismatches, (long)revoked[0], (long)A.PagingRevokedLeaves);
}

/* P2, the entry's side: after a destroy with the MAP held, the dead entry's
 * handle may name a new allocation at the recycled address. VidMm's UNMAP of
 * the range must not ask that new allocation whether it is busy: the entry
 * is a dead allocation's, so it is unmapped with no wait and no GPU off. */
static void p8_unmap_dead_entry_recycled_busy(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    uint64_t stamp;
    NTSTATUS s;
    unsigned delays;
    int ok;

    begin("C", "p8_unmap_dead_entry_recycled_busy");
    ok = v_tables(x, y);
    stamp = AgxwAllocationStampLocked(&A, x);
    p8_destroy_note(x);
    p8_free(x);
    model_add_allocation(x);                                  /* a new allocation at the recycled address */
    model_set_busy(x, TRUE);                                  /* and GPU work holds it */
    delays = model.delays;
    s = vidmm_unmap(&dev, x, 20000, 4);
    CHECK(ok && NT_SUCCESS(s) && !p8_live_entry_with_stamp(stamp) && model.delays == delays &&
              model.gpu_off_calls == 0u && A.PagingPoisoned == 0 && A.PagingUnmapHandleMismatches >= 1,
          "an UNMAP of a dead allocation's entry never waits on the new allocation its handle names (tables %d, "
          "0x%08x, waits %u, offs %u, mismatches %ld)", ok, s, model.delays - delays, model.gpu_off_calls,
          (long)A.PagingUnmapHandleMismatches);
}

/* The coordinator's P2 addition: the UNMAP dereferences neither a freed
 * allocation nor a freed device handle. Each case maps a range for a handle
 * that is a real heap block, frees the block (the destroy), and has VidMm
 * UNMAP the range naming it. The UNMAP runs in a child process: a read
 * through the freed block is caught by AddressSanitizer there, and the
 * child's exit says whether the case held. */
static HANDLE p8_freed_device;
static HANDLE p8_freed_allocation;

static int p8_in_child(int (*Body)(void))
{
    pid_t pid = fork();
    int status = 0;

    if (pid == 0)
        _exit(Body() ? 0 : 1);
    if (pid < 0 || waitpid(pid, &status, 0) != pid)
        return 0;
    return WIFEXITED(status) && WEXITSTATUS(status) == 0;
}

static int p8_no_live_entry_at(SIZE_T first)
{
    for (ULONG i = 0u; i < A.ApertureMappingCount; i++)
        if (A.ApertureMappings[i].InUse && !A.ApertureMappings[i].Dummy && A.ApertureMappings[i].OffsetInPages == first)
            return 0;
    return 1;
}

static int p8_unmap_destroyed_allocation_body(void)
{
    LONG before = A.PagingUnmapHandleMismatches;
    NTSTATUS s = vidmm_unmap(&dev, p8_freed_allocation, 20300, 4);
    return NT_SUCCESS(s) && p8_no_live_entry_at(20300) && A.PagingUnmapHandleMismatches > before;
}

static void p8_unmap_destroyed_allocation_no_read(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PFN_NUMBER pfns[4];
    NTSTATUS s;
    int ok, held;

    begin("C", "p8_unmap_destroyed_allocation_no_read");
    ok = v_tables(x, y);
    p8_freed_allocation = (HANDLE)malloc(64);
    model.heap_handle[model.heap_handles++] = p8_freed_allocation;
    model_add_allocation(p8_freed_allocation);
    for (unsigned i = 0; i < 4u; i++) pfns[i] = backing_pfn(0x1309, i);
    s = vidmm_map(&dev, p8_freed_allocation, 20300, 4, 0, pfns);
    p8_destroy_note(p8_freed_allocation);
    p8_free(p8_freed_allocation);
    free(p8_freed_allocation);                                /* the allocation's memory freed */
    held = p8_in_child(p8_unmap_destroyed_allocation_body);
    CHECK(ok && s == 0 && held,
          "an UNMAP naming a destroyed allocation never reads through its freed handle: it succeeds, unmaps the "
          "range and counts the mismatch (tables %d, map 0x%08x)", ok, s);
}

static int p8_unmap_destroyed_device_body(void)
{
    NTSTATUS s = vidmm_unmap(p8_freed_device, (HANDLE)0x1308, 20300, 4);
    return NT_SUCCESS(s) && p8_no_live_entry_at(20300);
}

static void p8_unmap_destroyed_device_no_read(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    PAGXW_DEVICE device;
    NTSTATUS s;
    int ok, held;

    begin("C", "p8_unmap_destroyed_device_no_read");
    ok = v_tables(x, y);
    device = (PAGXW_DEVICE)calloc(1, sizeof(*device));
    device->Magic = AGXW_DEVICE_MAGIC;
    device->Adapter = &A;
    device->KmdProcess = &proc;
    p8_freed_device = device;
    model_add_allocation(w);
    s = vidmm_map(device, w, 20300, 4, 0, NULL);
    free(device);                                             /* the device destroyed */
    held = p8_in_child(p8_unmap_destroyed_device_body);
    CHECK(ok && s == 0 && held,
          "an UNMAP naming a destroyed device never reads through its freed handle: it succeeds and unmaps the "
          "range (tables %d, map 0x%08x)", ok, s);
}

/* N3 (the delta reader's finding, the coordinator's ruling): the MAP's
 * live-overlap owner check never reads through a dead entry's handle, and
 * never asks or marks a new allocation at its recycled address. A dead
 * entry: an allocation destroyed while still mapped (P1, counted only),
 * its block freed. The owner check runs when the MAP overlaps more than one
 * live entry (one alone is answered as a replay or refused before it), so
 * the MAP spans the dead entry and a live allocation V's entry beside it. */
static int p8_map_over_dead_entry_body(void)
{
    (void)vidmm_map(&dev, (HANDLE)0x1308, 20302, 4, 0, NULL);
    return 1;                                                  /* reaching here: nothing read */
}

static void p8_map_over_dead_entry_no_read(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PFN_NUMBER pfns[4];
    NTSTATUS s;
    int ok, held;

    begin("C", "p8_map_over_dead_entry_no_read");
    ok = v_tables(x, y);
    p8_freed_allocation = (HANDLE)malloc(64);
    model.heap_handle[model.heap_handles++] = p8_freed_allocation;
    model_add_allocation(p8_freed_allocation);
    model_add_allocation((HANDLE)0x1308);
    for (unsigned i = 0; i < 4u; i++) pfns[i] = backing_pfn(0x1309, i);
    s = vidmm_map(&dev, p8_freed_allocation, 20300, 4, 0, pfns);
    model_add_allocation((HANDLE)0x130a);
    if (s == 0) s = vidmm_map(&dev, (HANDLE)0x130a, 20304, 4, 0, NULL);   /* V, live, beside it */
    p8_destroy_note(p8_freed_allocation);
    p8_free(p8_freed_allocation);
    free(p8_freed_allocation);
    held = p8_in_child(p8_map_over_dead_entry_body);
    CHECK(ok && s == 0 && held,
          "a MAP over a dead entry never reads through the destroyed allocation's freed handle (tables %d, map "
          "0x%08x)", ok, s);
}

static void p8_map_over_dead_entry_recycled_busy(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    unsigned delays;
    NTSTATUS s;
    int ok, i;

    begin("C", "p8_map_over_dead_entry_recycled_busy");
    ok = v_tables(x, y);
    model_add_allocation(w);
    model_add_allocation((HANDLE)0x130a);
    ok = ok && vidmm_map(&dev, (HANDLE)0x130a, 20004, 4, 0, NULL) == 0;   /* V, live, beside X */
    p8_destroy_note(x);
    p8_free(x);
    model_add_allocation(x);                                  /* a new allocation at the recycled address */
    model_set_busy(x, TRUE);                                  /* busy, with CPU users */
    i = model_allocation_index(x);
    if (i >= 0) model.cpu_user[i] = TRUE;
    delays = model.delays;
    s = vidmm_map(&dev, w, 20002, 4, 0, NULL);                /* partly over X's dead entry */
    CHECK(ok && i >= 0 && model.delays == delays && !model.cpu_revoked[i] && model.gpu_off_calls == 0u,
          "a MAP over a dead entry never asks the new allocation at its recycled address, nor marks its CPU users "
          "(tables %d, map 0x%08x detail %ld, waits %u, revoked %d, offs %u)", ok, s, (long)A.PagingFailureDetail,
          model.delays - delays, i >= 0 ? model.cpu_revoked[i] : -1, model.gpu_off_calls);
}

/* The table's other paging-path read: the VIRTUAL op's content owner read
 * the entry's device through its handle. W mapped by a device that is then
 * destroyed; a TRANSFER of W that is zero-and-mark looks its owner up. */
static int p8_virtual_owner_device_destroyed_body(void)
{
    ULONG d = 0;
    LONG marks = process_marks(&d);
    NTSTATUS s = v_transfer((HANDLE)0x1308, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 3u * 16384u);
    return NT_SUCCESS(s) && process_marks(&d) > marks;
}

static void p8_virtual_owner_device_destroyed(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    PAGXW_DEVICE device;
    NTSTATUS s;
    int ok, held;

    begin("C", "p8_virtual_owner_device_destroyed");
    ok = v_tables(x, y);
    device = (PAGXW_DEVICE)calloc(1, sizeof(*device));
    device->Magic = AGXW_DEVICE_MAGIC;
    device->Adapter = &A;
    device->KmdProcess = &proc;
    model_add_allocation(w);
    s = vidmm_map(device, w, 20200, 4, 0, NULL);
    free(device);                                             /* the device destroyed, W alive */
    held = p8_in_child(p8_virtual_owner_device_destroyed_body);
    CHECK(ok && s == 0 && held,
          "the VIRTUAL op's content owner never reads through a destroyed device: W's owner is still marked "
          "(tables %d, map 0x%08x)", ok, s);
}

/* N2 (the coordinator's ruling): a live entry whose allocation is dead
 * never blocks a MAP. Every such entry over the MAP's range is unmapped
 * first by the UNMAP path, inside the same request, counted; the MAP is
 * then planned anew and goes on. A dead allocation: destroyed while mapped
 * (P1: counted only) and freed. */
static void p8_dead(HANDLE h)
{
    p8_destroy_note(h);
    p8_free(h);
}

static int p8_live_entry_for(HANDLE h, SIZE_T first)
{
    uint64_t stamp = AgxwAllocationStampLocked(&A, h);

    for (ULONG i = 0u; i < A.ApertureMappingCount; i++)
        if (A.ApertureMappings[i].InUse && !A.ApertureMappings[i].Dummy && A.ApertureMappings[i].Allocation == h &&
            A.ApertureMappings[i].AllocationStamp == stamp && stamp != 0u && A.ApertureMappings[i].OffsetInPages == first)
            return 1;
    return 0;
}

static void p8_map_dead_case(const char *name, SIZE_T first, SIZE_T pages, int dummy_beside)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308, z = (HANDLE)0x130b;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    uint64_t dead;
    LONG revoked;
    NTSTATUS s[2] = {0, 0};
    int ok;

    begin("C", name);
    ok = v_tables(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    model_add_allocation(w);
    if (dummy_beside) {
        model_add_allocation(z);
        s[0] = vidmm_map(&dev, z, 20004, 4, 0, NULL);
        if (s[0] == 0) s[0] = vidmm_unmap(&dev, z, 20004, 4);       /* a dummy beside X's entry */
    }
    dead = AgxwAllocationStampLocked(&A, x);
    p8_dead(x);
    revoked = A.PagingRevokedLeaves;
    s[1] = vidmm_map(&dev, w, first, pages, 0, NULL);
    CHECK(ok && leaf != NULL && all_success(s, 2) && !p8_live_entry_with_stamp(dead) && p8_live_entry_for(w, first) &&
              twin_get(leaf, 0) == 0u && A.PagingRevokedLeaves > revoked && A.PagingMapDeadEntriesUnmapped == 1,
          "a MAP over a dead allocation's entry unmaps it first by the UNMAP path (revoked, counted) and goes on "
          "(tables %d, 0x%08x 0x%08x, dead unmapped %ld, revoked %ld->%ld)", ok, s[0], s[1],
          (long)A.PagingMapDeadEntriesUnmapped, (long)revoked, (long)A.PagingRevokedLeaves);
}

/* N2, the recycled address: the dead entry's handle names a new allocation,
 * busy and with CPU users; the implied UNMAP neither asks nor marks it. */
static void p8_map_dead_recycled_busy(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    unsigned delays;
    NTSTATUS s;
    int ok, i;

    begin("C", "p8_map_dead_recycled_busy");
    ok = v_tables(x, y);
    model_add_allocation(w);
    p8_dead(x);
    model_add_allocation(x);                                  /* a new allocation at the recycled address */
    model_set_busy(x, TRUE);
    i = model_allocation_index(x);
    if (i >= 0) model.cpu_user[i] = TRUE;
    delays = model.delays;
    s = vidmm_map(&dev, w, 20000, 4, 0, NULL);
    CHECK(ok && i >= 0 && NT_SUCCESS(s) && p8_live_entry_for(w, 20000) && model.delays == delays &&
              !model.cpu_revoked[i] && model.gpu_off_calls == 0u && A.PagingMapDeadEntriesUnmapped == 1,
          "a MAP over a dead entry whose handle now names a busy new allocation goes on without asking or marking "
          "it (tables %d, 0x%08x, waits %u, revoked %d, dead unmapped %ld)", ok, s, model.delays - delays,
          i >= 0 ? model.cpu_revoked[i] : -1, (long)A.PagingMapDeadEntriesUnmapped);
}

/* N2, a wait inside the implied UNMAP: the dead entry is still held by the
 * display (a dead allocation has no CPU users the UNMAP can ask: its owner
 * checks ask only a live allocation). The UNMAP releases DeviceLock while
 * the flip worker removes the range from the display's DART; the MAP is
 * then planned anew from the ledger as it stands and goes on. */
static void p8_map_dead_unmap_waits(void)
{
    HANDLE q = (HANDLE)0x120b, w = (HANDLE)0x1308;
    unsigned delays;
    NTSTATUS s[2];

    begin("C", "p8_map_dead_unmap_waits");
    s[0] = display_holds(q, 300, 16);
    model.ack_after = 2u;
    p8_dead(q);
    model_add_allocation(w);
    delays = model.delays;
    s[1] = vidmm_map(&dev, w, 300, 16, 0, NULL);
    CHECK(all_success(s, 2) && model.delays > delays && !model_dart_names(300, 16) && p8_live_entry_for(w, 300) &&
              A.PagingMapDeadEntriesUnmapped == 1,
          "a MAP whose implied UNMAP waits for the display, with DeviceLock released, is planned anew after it and "
          "goes on (0x%08x 0x%08x, waits %u, dead unmapped %ld)", s[0], s[1], model.delays - delays,
          (long)A.PagingMapDeadEntriesUnmapped);
}

/* The coordinator's ruling on DestroyPending ((b), now): for the MAP's
 * implied unmap, an entry whose allocation Windows has destroyed but whose
 * destroy we deferred (DestroyPending: a flip slot or an open count still
 * held it; the allocation stays in the live list) is treated as a dead
 * allocation's entry, counted on its own. The UNMAP path governs it. In the
 * model the deferral is the allocation's DestroyPending; the flip-slot hold
 * and the open-count hold differ only in Memory.c, which the paging side
 * does not see. */
static void p8_destroy_deferred(HANDLE h)
{
    int i = model_allocation_index(h);

    p8_destroy_note(h);
    if (i >= 0) model.destroy_pending[i] = TRUE;
}

static void p8_map_pending_case(const char *name, SIZE_T first, SIZE_T pages)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    uint64_t stamp;
    NTSTATUS s;
    int ok;

    begin("C", name);
    ok = v_tables(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    model_add_allocation(w);
    stamp = AgxwAllocationStampLocked(&A, x);
    p8_destroy_deferred(x);
    s = vidmm_map(&dev, w, first, pages, 0, NULL);
    CHECK(ok && leaf != NULL && NT_SUCCESS(s) && !p8_live_entry_with_stamp(stamp) && p8_live_entry_for(w, first) &&
              twin_get(leaf, 0) == 0u && A.PagingMapDestroyPendingUnmapped == 1 && A.PagingMapDeadEntriesUnmapped == 0,
          "a MAP over a destroy-pending allocation's entry unmaps it first by the UNMAP path, counted on its own, "
          "and goes on (tables %d, 0x%08x, pending unmapped %ld, dead unmapped %ld)", ok, s,
          (long)A.PagingMapDestroyPendingUnmapped, (long)A.PagingMapDeadEntriesUnmapped);
}

/* The display-held wait inside the implied unmap: the flip slot's scan-out
 * still names the range; the UNMAP waits for the flip worker to remove it,
 * DeviceLock released; the MAP is planned anew after it. Then the pending
 * destroy retires (the allocation's memory freed): the retire does not
 * touch the ledger, whose entries are already dummies, and VidMm's own
 * later UNMAP of the range is harmless: success, nothing unmapped or
 * revoked twice. */
static void p8_map_pending_display_wait_then_retire(void)
{
    HANDLE q = (HANDLE)0x120b, w = (HANDLE)0x1308;
    unsigned delays;
    LONG revoked, destroyed;
    NTSTATUS s[3];

    begin("C", "p8_map_pending_display_wait_then_retire");
    s[0] = display_holds(q, 300, 16);
    model.ack_after = 2u;
    p8_destroy_deferred(q);
    model_add_allocation(w);
    delays = model.delays;
    s[1] = vidmm_map(&dev, w, 300, 8, 0, NULL);              /* over the first half */
    revoked = A.PagingRevokedLeaves;
    destroyed = A.PagingDestroyedMappedEntries;
    p8_free(q);                                               /* the pending destroy retires */
    s[2] = vidmm_unmap(&dev, q, 308, 8);                      /* VidMm's own UNMAP of the rest, later */
    CHECK(all_success(s, 3) && model.delays > delays && !model_dart_names(300, 16) && p8_live_entry_for(w, 300) &&
              p8_no_live_entry_at(300) == 0 && A.PagingMapDestroyPendingUnmapped == 1 &&
              A.PagingRevokedLeaves == revoked && A.PagingDestroyedMappedEntries == destroyed,
          "a MAP over a destroy-pending entry the display still holds waits for the display inside its unmap, goes "
          "on, and after the retire VidMm's own UNMAP does nothing twice (0x%08x 0x%08x 0x%08x, waits %u, pending "
          "unmapped %ld)", s[0], s[1], s[2], model.delays - delays, (long)A.PagingMapDestroyPendingUnmapped);
}

/* The delta reader's M3: the implied unmaps ran before the MAP's own
 * argument check, so a malformed MAP changed the ledger before it was
 * refused. A MAP naming an allocation the driver does not know, over a
 * dead entry: refused, and nothing changes. */
static void p8_map_malformed_over_dead_changes_nothing(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    uint64_t stamp;
    LONG revoked;
    NTSTATUS s;
    int ok;

    begin("C", "p8_map_malformed_over_dead_changes_nothing");
    ok = v_tables(x, y);
    stamp = AgxwAllocationStampLocked(&A, x);
    p8_dead(x);
    revoked = A.PagingRevokedLeaves;
    s = vidmm_map(&dev, (HANDLE)0x13fe, 20000, 4, 0, NULL);  /* an allocation the driver does not know */
    CHECK(ok && !NT_SUCCESS(s) && A.PagingFailureDetail == 201 && p8_live_entry_with_stamp(stamp) &&
              A.PagingRevokedLeaves == revoked && A.PagingMapDeadEntriesUnmapped == 0,
          "a malformed MAP over a dead entry is refused and changes nothing (tables %d, 0x%08x, detail %ld, dead "
          "unmapped %ld)", ok, s, (long)A.PagingFailureDetail, (long)A.PagingMapDeadEntriesUnmapped);
}

/* The delta reader's M2: a MAP admits an open-allocation handle
 * (AgxwAllocationFromDriverHandle resolves it to its allocation), but the
 * lookups by value walked only the allocation list, so an entry MAPped with
 * an open handle looked dead: N2 unmapped it under an overlapping MAP, and
 * the owner checks (AgxwMappingLiveOwnerLocked) skipped its allocation. The
 * entry is its allocation's: dead only when that allocation is (the
 * stamp), whatever becomes of the open handle. */
static void p8_open(HANDLE open, HANDLE allocation)
{
    model.open[model.opens].open = open;
    model.open[model.opens].allocation = allocation;
    model.opens++;
}

static void p8_close(HANDLE open)
{
    for (unsigned i = 0; i < model.opens; i++)
        if (model.open[i].open == open) model.open[i].open = NULL;
}

/* The coordinator's case: a MAP named with an open handle, then an
 * overlapping MAP: not dead, refused as a live overlap. */
static void p8_map_open_handle_not_dead(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, z = (HANDLE)0x1311, o = (HANDLE)0x1312, w = (HANDLE)0x1308;
    uint64_t stamp;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_map_open_handle_not_dead");
    ok = v_tables(x, y);
    model_add_allocation(z);
    p8_open(o, z);
    stamp = AgxwAllocationStampLocked(&A, z);
    s[0] = vidmm_map(&dev, o, 20400, 4, 0, NULL);
    model_add_allocation(w);
    s[1] = vidmm_map(&dev, w, 20402, 4, 0, NULL);
    CHECK(ok && s[0] == 0 && !NT_SUCCESS(s[1]) && A.PagingFailureDetail == 203 && p8_live_entry_with_stamp(stamp) &&
              A.PagingMapDeadEntriesUnmapped == 0 && A.PagingMapDestroyPendingUnmapped == 0,
          "an entry MAPped with an open handle is not dead: an overlapping MAP is refused as a live overlap "
          "(tables %d, 0x%08x 0x%08x, detail %ld, dead unmapped %ld)", ok, s[0], s[1], (long)A.PagingFailureDetail,
          (long)A.PagingMapDeadEntriesUnmapped);
}

/* Its owner checks are asked: an UNMAP of the range waits out the busy
 * allocation behind the open handle. */
static void p8_unmap_open_handle_owner_checked(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, z = (HANDLE)0x1311, o = (HANDLE)0x1312;
    unsigned delays;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_unmap_open_handle_owner_checked");
    ok = v_tables(x, y);
    model_add_allocation(z);
    p8_open(o, z);
    s[0] = vidmm_map(&dev, o, 20400, 4, 0, NULL);
    model_set_busy(z, TRUE);
    delays = model.delays;
    model.busy_clear_after = delays + 2u;
    s[1] = vidmm_unmap(&dev, o, 20400, 4);
    CHECK(ok && all_success(s, 2) && model.delays > delays && model.delay_with_lock == 0u && p8_no_live_entry_at(20400),
          "an UNMAP of an entry MAPped with an open handle waits out the busy allocation behind it (tables %d, "
          "0x%08x 0x%08x, waits %u)", ok, s[0], s[1], model.delays - delays);
}

/* The ruling on DestroyPending applies to the allocation behind the open
 * handle: the overlapping MAP unmaps the entry first, counted as pending. */
static void p8_map_open_handle_destroy_pending(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, z = (HANDLE)0x1311, o = (HANDLE)0x1312, w = (HANDLE)0x1308;
    uint64_t stamp;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_map_open_handle_destroy_pending");
    ok = v_tables(x, y);
    model_add_allocation(z);
    p8_open(o, z);
    stamp = AgxwAllocationStampLocked(&A, z);
    s[0] = vidmm_map(&dev, o, 20400, 4, 0, NULL);
    p8_destroy_deferred(z);
    model_add_allocation(w);
    s[1] = vidmm_map(&dev, w, 20402, 4, 0, NULL);
    CHECK(ok && all_success(s, 2) && !p8_live_entry_with_stamp(stamp) && p8_live_entry_for(w, 20402) &&
              A.PagingMapDestroyPendingUnmapped == 1 && A.PagingMapDeadEntriesUnmapped == 0,
          "a MAP over an open-handle entry of a destroy-pending allocation unmaps it first, counted as pending "
          "(tables %d, 0x%08x 0x%08x, pending unmapped %ld, dead unmapped %ld)", ok, s[0], s[1],
          (long)A.PagingMapDestroyPendingUnmapped, (long)A.PagingMapDeadEntriesUnmapped);
}

/* The open handle closed (its node freed) while the allocation lives: the
 * entry is still its allocation's, an overlapping MAP is still refused as
 * a live overlap, and nothing reads through the freed open node (the child
 * runs under AddressSanitizer). */
static uint64_t p8_open_stamp;

static int p8_map_open_closed_body(void)
{
    NTSTATUS s = vidmm_map(&dev, (HANDLE)0x1308, 20402, 4, 0, NULL);

    return !NT_SUCCESS(s) && A.PagingFailureDetail == 203 && p8_live_entry_with_stamp(p8_open_stamp) &&
           A.PagingMapDeadEntriesUnmapped == 0;
}

static void p8_map_open_handle_closed_allocation_live(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, z = (HANDLE)0x1311, o;
    NTSTATUS s;
    int ok, held;

    begin("C", "p8_map_open_handle_closed_allocation_live");
    ok = v_tables(x, y);
    o = (HANDLE)malloc(64);
    model.heap_handle[model.heap_handles++] = o;
    model_add_allocation(z);
    p8_open(o, z);
    p8_open_stamp = AgxwAllocationStampLocked(&A, z);
    s = vidmm_map(&dev, o, 20400, 4, 0, NULL);
    model_add_allocation((HANDLE)0x1308);
    p8_close(o);
    free(o);                                                  /* CloseAllocation: the open node freed */
    held = p8_in_child(p8_map_open_closed_body);
    CHECK(ok && s == 0 && held,
          "an entry MAPped with an open handle stays its allocation's after the handle is closed: an overlapping "
          "MAP is refused as a live overlap and nothing reads the freed open node (tables %d, map 0x%08x)", ok, s);
}

static void p8_map_dead_cases(void)
{
    p8_map_open_handle_not_dead();
    p8_unmap_open_handle_owner_checked();
    p8_map_open_handle_destroy_pending();
    p8_map_open_handle_closed_allocation_live();
    p8_map_malformed_over_dead_changes_nothing();
    p8_map_pending_case("p8_map_pending_flip_slot_exact", 20000, 4);
    p8_map_pending_case("p8_map_pending_flip_slot_partial", 20002, 4);
    p8_map_pending_case("p8_map_pending_open_count_exact", 20000, 4);
    p8_map_pending_case("p8_map_pending_open_count_partial", 19998, 4);
    p8_map_pending_display_wait_then_retire();
    p8_map_dead_case("p8_map_dead_exact_range", 20000, 4, 0);
    p8_map_dead_case("p8_map_dead_partial_from_below", 20002, 4, 0);
    p8_map_dead_case("p8_map_dead_partial_from_above", 19998, 4, 0);
    p8_map_dead_case("p8_map_dead_and_dummy", 20002, 6, 1);
    p8_map_dead_recycled_busy();
    p8_map_dead_unmap_waits();
}

/* The review of 524c583e: the entry's owner process is matched by value,
 * so a new process created at a destroyed one's address would match it (the
 * ABA the allocation stamp closed). Process P maps W through its device; P
 * is destroyed and a new process Q is created in the same block (a new
 * ordinal); a zero-and-mark on W's entry must not mark Q, and with no live
 * owner takes the path of an entry whose owner is gone (the GPU off). */
static void p8_virtual_owner_process_recycled(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302, w = (HANDLE)0x1308;
    PAGXW_PROCESS block;
    PAGXW_DEVICE device;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_virtual_owner_process_recycled");
    ok = v_tables(x, y);
    block = (PAGXW_PROCESS)calloc(1, sizeof(*block));
    block->Magic = AGXW_PROCESS_MAGIC;
    block->Adapter = &A;
    block->NumPasid = 1u;
    block->DirectBindingGeneration = 100u;                    /* P */
    block->Next = proc.Next;
    proc.Next = block;
    device = (PAGXW_DEVICE)calloc(1, sizeof(*device));
    device->Magic = AGXW_DEVICE_MAGIC;
    device->Adapter = &A;
    device->KmdProcess = block;
    model_add_allocation(w);
    s[0] = vidmm_map(device, w, 20200, 4, 0, NULL);
    free(device);
    block->DirectBindingGeneration = 101u;                    /* P destroyed, Q created at its address */
    block->G17DroppedUpdates = 0;
    s[1] = v_transfer(w, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 3u * 16384u);   /* zero-and-mark on W */
    CHECK(ok && all_success(s, 2) && block->G17DroppedUpdates == 0 && model.gpu_off_calls == 1u,
          "a zero-and-mark never marks a new process created at the owner's address: no live owner, the GPU off "
          "(tables %d, 0x%08x 0x%08x, new process marked %ld, offs %u)", ok, s[0], s[1], (long)block->G17DroppedUpdates,
          model.gpu_off_calls);
    proc.Next = block->Next;
    free(block);
}

static void p8_unmap_handle_cases(void)
{
    p8_virtual_owner_process_recycled();
    p8_map_over_dead_entry_no_read();
    p8_map_over_dead_entry_recycled_busy();
    p8_virtual_owner_device_destroyed();
    p8_unmap_destroyed_allocation_no_read();
    p8_unmap_destroyed_device_no_read();
    p8_unmap_handle_case("p8_unmap_freed_handle", 0);
    p8_unmap_handle_case("p8_unmap_null_handle", 1);
    p8_unmap_handle_case("p8_unmap_other_allocation_handle", 2);
    p8_unmap_dead_entry_recycled_busy();
}

/* Point 2(b): DestroyAllocation's purge, called as Memory.c's
 * AgxwDestroyAllocationSingle calls it (DeviceLock held, before the
 * allocation's memory is freed). */
static NTSTATUS p8_destroy(HANDLE h)
{
    NTSTATUS s;

    AgxwPagingLock(&A);
    s = AgxwApertureUnmapDestroyedAllocationLocked(&A, h, AgxwAllocationStampLocked(&A, h));
    AgxwPagingUnlock(&A);
    return s;
}

/* No live ledger entry names the allocation Allocation with stamp Stamp. */
static int p8_no_live_entry(HANDLE h, uint64_t stamp)
{
    for (ULONG i = 0u; i < A.ApertureMappingCount; i++)
        if (A.ApertureMappings[i].InUse && !A.ApertureMappings[i].Dummy && A.ApertureMappings[i].Allocation == h &&
            A.ApertureMappings[i].AllocationStamp == stamp)
            return 0;
    return 1;
}

/* The coordinator's case: a destroy with the MAP held and no new allocation
 * after it. The entry is a dummy, the frames are revoked, and VidMm's later
 * UNMAP of the same range is harmless: success, nothing done twice. */
static void p8_destroy_mapped_no_new_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    PAGXW_PAGE_TABLE_SHADOW leaf;
    uint64_t stamp;
    LONG revoked[2], marks[2];
    unsigned journal;
    NTSTATUS s[2];
    ULONG d = 0;
    int ok, dummy;

    begin("C", "p8_destroy_mapped_no_new_allocation");
    ok = v_tables(x, y);
    leaf = twin_of(U_LEAF_PA, &proc);
    stamp = AgxwAllocationStampLocked(&A, x);
    journal = model.journal;
    s[0] = p8_destroy(x);
    dummy = p8_no_live_entry(x, stamp);
    revoked[0] = A.PagingRevokedLeaves;
    marks[0] = process_marks(&d);
    p8_free(x);                                                /* P2: the handle names freed memory now */
    s[1] = vidmm_unmap(&dev, x, 20000, 4);                     /* VidMm's own UNMAP, later */
    revoked[1] = A.PagingRevokedLeaves;
    marks[1] = process_marks(&d);
    CHECK(ok && leaf != NULL && all_success(s, 2) && dummy && twin_get(leaf, 0) == 0u && revoked[0] >= 1 &&
              revoked[1] == revoked[0] && marks[1] == marks[0] && p8_no_live_entry(x, stamp) &&
              A.PagingDestroyedMappedEntries == 1 && A.PagingDestroyedMappedPages == 4 && model.journal > journal,
          "a destroy with the MAP held unmaps it by the UNMAP path: the entry a dummy, the frames revoked, counted "
          "and journalled; VidMm's later UNMAP of the range does nothing twice (tables %d, 0x%08x 0x%08x, dummy %d, "
          "leaf 0x%llx, revoked %ld->%ld, entries %ld pages %ld)", ok, s[0], s[1], dummy,
          leaf ? (unsigned long long)twin_get(leaf, 0) : 0ull, (long)revoked[0], (long)revoked[1],
          (long)A.PagingDestroyedMappedEntries, (long)A.PagingDestroyedMappedPages);
}

/* The coordinator's listed case: a destroy with the MAP held, then a new
 * allocation at the same address, with a FILL and a TRANSFER on it: zero
 * bytes reach the old pages, and the old entry is gone. */
static void p8_destroy_mapped_then_new_allocation(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    const uintptr_t fresh = 0x1309;
    PFN_NUMBER pfns[4];
    uint8_t old[16384];
    uint64_t stamp;
    NTSTATUS s[4];
    int ok, kept;

    begin("C", "p8_destroy_mapped_then_new_allocation");
    ok = v_tables(x, y);
    v_bytes(x, y);
    memcpy(old, v_frame((uintptr_t)x, 0), sizeof(old));
    stamp = AgxwAllocationStampLocked(&A, x);
    s[0] = p8_destroy(x);
    p8_recreate(x);
    for (unsigned i = 0; i < 4u; i++) pfns[i] = backing_pfn(fresh, i);
    s[1] = vidmm_map(&dev, x, 20200, 4, 0, pfns);
    s[2] = v_fill(x, 0, 16384u, 0x5a5a5a5au, U_LEAF_VA + 3u * 16384u);
    s[3] = v_transfer(x, 0, 16384u, U_LEAF_VA, U_LEAF_VA + 3u * 16384u);
    kept = memcmp(old, v_frame((uintptr_t)x, 0), sizeof(old)) == 0;
    CHECK(ok && all_success(s, 4) && kept && p8_no_live_entry(x, stamp) && A.PagingDestroyedMappedEntries == 1 &&
              A.PagingLedgerStampMismatches == 0,
          "after a destroy with the MAP held, a new allocation at the same address reaches none of the old pages "
          "and meets no old entry (tables %d, 0x%08x 0x%08x 0x%08x 0x%08x, kept %d, entries %ld, mismatches %ld)", ok,
          s[0], s[1], s[2], s[3], kept, (long)A.PagingDestroyedMappedEntries, (long)A.PagingLedgerStampMismatches);
}

/* A destroy after VidMm's own UNMAP finds nothing to do and counts nothing. */
static void p8_destroy_unmapped_does_nothing(void)
{
    HANDLE x = (HANDLE)0x1301, y = (HANDLE)0x1302;
    LONG revoked;
    unsigned journal;
    NTSTATUS s[2];
    int ok;

    begin("C", "p8_destroy_unmapped_does_nothing");
    ok = v_tables(x, y);
    s[0] = vidmm_unmap(&dev, x, 20000, 4);
    revoked = A.PagingRevokedLeaves;
    journal = model.journal;
    s[1] = p8_destroy(x);
    CHECK(ok && all_success(s, 2) && A.PagingRevokedLeaves == revoked && A.PagingDestroyedMappedEntries == 0 &&
              A.PagingDestroyedMappedPages == 0 && model.journal == journal,
          "a destroy of an allocation VidMm already unmapped does nothing (tables %d, 0x%08x 0x%08x, entries %ld)",
          ok, s[0], s[1], (long)A.PagingDestroyedMappedEntries);
}

static void cases_178_paging(void)
{
    p8_virtual_frame_of_another_allocation();
    p8_virtual_fill_backing_unmapped();
    p8_virtual_transfer_to_another_allocation();
    p8_virtual_transfer_source_unreadable();
    p8_virtual_no_leaf_marks_owner();
    p8_virtual_unresolved_allocation();
    p8_virtual_midway_failure();
    p8_virtual_legacy_unchanged();
    p8_virtual_fill_revoked_mid_range();
    p8_virtual_fill_uncovered_page();
    p8_virtual_transfer_live_part();
    p8_virtual_unresolved_live();
    p8_virtual_zero_mark_no_owner();
    p8_virtual_backing_write_failure();
    p8_virtual_malformed_refused();
    p8_virtual_legacy_not_owned();
    p8_virtual_legacy_chunk_failure();
    p8_virtual_range_past_allocation();
    p8_virtual_phase_mismatch();
    p8_virtual_legacy_point1_refusals();
    p8_virtual_not_owned_by_side_and_mapper();
    p8_initial_pte_segment_one();
    p8_system_va_one_exit();
    p8_system_one_exit_not_placed();
    p8_system_flagged_one_exit();
    p8_directory_refusal_one_exit();
    p8_copy_after_paging_hole();
    p8_copy_shape_skip_after_hole();
    p8_census_virtual_ops();
    p8_root_invalidate_from();
    p8_root_invalidate_all_and_past_end();
    p8_root_invalidate_not_its_root();
    p8_root_invalidate_transaction_open();
    p8_ledger_outlives_allocation();
    p8_ledger_replay_new_allocation();
    p8_destroy_mapped_no_new_allocation();
    p8_destroy_mapped_then_new_allocation();
    p8_destroy_unmapped_does_nothing();
    p8_destroy_counts_only();
    p8_unmap_handle_cases();
    p8_map_dead_cases();
}
