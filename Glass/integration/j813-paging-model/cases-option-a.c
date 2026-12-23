/* SPDX-License-Identifier: MIT
 *
 * Option A (G17 firmware-reserved 1 GiB local pool + Segment 2 + real local
 * TRANSFER / FILL / DISCARD / VIRTUAL_TRANSFER / VIRTUAL_FILL): paging-model
 * cases against the REAL code of km/AppleAgxWddmPaging.c. Included by run.py
 * after cases-boot2-*.c; entry is cases_option_a().
 */

#define OA_POOL_BASE UINT64_C(0x10394000000)
#define OA_POOL_SIZE UINT64_C(0x40000000)

static void oa_enable_g17_local_pool(void)
{
    memset(&A.BackingPoolPartition, 0, sizeof(A.BackingPoolPartition));
    A.BackingPoolPartition.vidmm_local_base = OA_POOL_BASE;
    A.BackingPoolPartition.vidmm_local_size = OA_POOL_SIZE;
    A.BackingPoolPartition.vidmm_local_page_count =
        (uint32_t)(OA_POOL_SIZE >> AGXW_BACKING_POOL_V1_PAGE_SHIFT);
    A.G17LocalPoolReady = 1;
}

static DXGK_PTE oa_local_pte(uint64_t segment_offset_bytes)
{
    DXGK_PTE p;

    memset(&p, 0, sizeof(p));
    p.Valid = 1;
    p.Segment = AGXW_SEGMENT_LOCAL;
    p.PageAddress = segment_offset_bytes >> PAGE_SHIFT;
    return p;
}

/* OA1: UPDATE_PAGE_TABLE with Use64KBPages=1 and Segment==AGXW_SEGMENT_LOCAL
 * maps direct 16 KiB UAT leaves inside [OA_POOL_BASE, OA_POOL_BASE+OA_POOL_SIZE)
 * with zero detail 197, zero dropped updates, and zero process marks. */
static void oa1_update_local_64k_direct(void)
{
    HANDLE x = (HANDLE)0x2101;
    PAGXW_PAGE_TABLE_SHADOW t;
    NTSTATUS si, su;
    ULONG d = 0u;
    int match = 1;

    begin("OA", "oa1_update_local_64k_direct");
    oa_enable_g17_local_pool();
    A.ProcessList = &proc;
    proc.NumPasid = 1u;
    model.native_local = TRUE;
    model_add_allocation(x);
    memset(vidmm_table_page, 0x5a, sizeof(vidmm_table_page));
    model_add_cpu_page(vidmm_table_page, U_LEAF_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    /* InitialUpdate | Repeat | Use64KBPages (0x2 | 0x1 | 0x8 = 0xb), 512 64K entries */
    si = vidmm_update(0, 0xbu, 0, 512u, U_LEAF_VA, NULL, &proc, vidmm_table_page, 0);
    /* Map 4 consecutive 64 KiB local pages (256 KiB = 16 UAT 16 KiB leaves) at seg offset 1 MiB. */
    memset(u_ptes, 0, sizeof(u_ptes));
    for (unsigned i = 0; i < 4u; i++)
        u_ptes[i] = oa_local_pte(UINT64_C(0x100000) + (uint64_t)i * 65536u);
    su = vidmm_update(0, 0x8u, 0, 4u, U_LEAF_VA, x, &proc, vidmm_table_page, 0);
    t = twin_of(U_LEAF_PA, &proc);
    for (unsigned i = 0; t != NULL && i < 16u; i++) {
        uint64_t e = twin_get(t, i);
        uint64_t want = OA_POOL_BASE + UINT64_C(0x100000) + (uint64_t)i * 16384u;
        if ((e & 1u) == 0u || (e & U_FRAME_MASK) != want || page_get(vidmm_table_page, i) != e)
            match = 0;
    }
    CHECK(NT_SUCCESS(si) && NT_SUCCESS(su) && t != NULL && match &&
              A.PagingDroppedUpdates == 0 && process_marks(&d) == 0 &&
              A.LocalSegmentRangeRejects == 0 && A.PagingShadowGroups == 0,
          "64 KiB local UPDATE expands to 16 direct 16 KiB leaves in G17 pool with 0 drops and 0 shadows "
          "(0x%08x 0x%08x, match %d, drops %ld, marks %ld, rejects %lld)",
          si, su, match, (long)A.PagingDroppedUpdates, (long)process_marks(&d),
          (long long)A.LocalSegmentRangeRejects);
}

/* OA2: UPDATE_PAGE_TABLE with Use64KBPages=0 (4 KiB PTEs) on Segment==2 for a
 * 17 MB-class shared surface coalesces 100% into direct 16 KiB UAT leaves with
 * zero detail 197 and zero process marks. */
static void oa2_update_local_4k_coalesce(void)
{
    HANDLE shared = (HANDLE)0x2102;
    PAGXW_PAGE_TABLE_SHADOW t;
    NTSTATUS si, su1, su2;
    ULONG d = 0u;
    int match = 1;

    begin("OA", "oa2_update_local_4k_coalesce");
    oa_enable_g17_local_pool();
    A.ProcessList = &proc;
    proc.NumPasid = 1u;
    model.native_local = TRUE;
    model.plan_size = UINT64_C(17039360); /* exact 2560x1664x4 boot 184 surface */
    model_add_allocation(shared);
    memset(vidmm_table_page, 0x5a, sizeof(vidmm_table_page));
    model_add_cpu_page(vidmm_table_page, U_LEAF_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    si = vidmm_update(0, 0x3u, 0, 8192u, U_LEAF_VA, NULL, &proc, vidmm_table_page, 0);
    /* First 1024 4 KiB PTEs (4 MiB = 256 UAT leaves) at seg offset 64 MiB. */
    memset(u_ptes, 0, sizeof(u_ptes));
    for (unsigned i = 0; i < 1024u; i++)
        u_ptes[i] = oa_local_pte(UINT64_C(0x04000000) + (uint64_t)i * 4096u);
    su1 = vidmm_update(0, 0x0u, 0, 1024u, U_LEAF_VA, shared, &proc, vidmm_table_page, 0);
    /* Remaining 3136 4 KiB PTEs (total 4160 4 KiB = 1040 16 KiB = 17,039,360 bytes). */
    memset(u_ptes, 0, sizeof(u_ptes));
    for (unsigned i = 0; i < 3136u; i++)
        u_ptes[i] = oa_local_pte(UINT64_C(0x04000000) + (uint64_t)(1024u + i) * 4096u);
    su2 = vidmm_update(0, 0x0u, 1024u, 3136u, U_LEAF_VA + UINT64_C(0x400000),
                       shared, &proc, vidmm_table_page, 0);
    t = twin_of(U_LEAF_PA, &proc);
    for (unsigned i = 0; t != NULL && i < 1040u; i++) {
        uint64_t e = twin_get(t, i);
        uint64_t want = OA_POOL_BASE + UINT64_C(0x04000000) + (uint64_t)i * 16384u;
        if ((e & 1u) == 0u || (e & U_FRAME_MASK) != want)
            match = 0;
    }
    CHECK(NT_SUCCESS(si) && NT_SUCCESS(su1) && NT_SUCCESS(su2) && t != NULL && match &&
              A.PagingDroppedUpdates == 0 && process_marks(&d) == 0 &&
              A.PagingShadowGroups == 0,
          "4 KiB local UPDATE for 17 MB shared surface coalesces all 1040 16 KiB leaves with 0 drops "
          "(0x%08x 0x%08x 0x%08x, match %d, drops %ld, marks %ld)",
          si, su1, su2, match, (long)A.PagingDroppedUpdates, (long)process_marks(&d));
}

/* OA3: Local Segment 2 offset past pool size is refused cleanly (never maps
 * past OA_POOL_BASE + OA_POOL_SIZE). */
static void oa3_update_local_out_of_range(void)
{
    HANDLE x = (HANDLE)0x2103;
    PAGXW_PAGE_TABLE_SHADOW t;
    NTSTATUS si, su;
    ULONG d = 0u;

    begin("OA", "oa3_update_local_out_of_range");
    oa_enable_g17_local_pool();
    A.ProcessList = &proc;
    proc.NumPasid = 1u;
    model.native_local = TRUE;
    model_add_allocation(x);
    memset(vidmm_table_page, 0, sizeof(vidmm_table_page));
    model_add_cpu_page(vidmm_table_page, U_LEAF_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    si = vidmm_update(0, 0xbu, 0, 512u, U_LEAF_VA, NULL, &proc, vidmm_table_page, 0);
    /* Segment offset == OA_POOL_SIZE (past 1 GiB end!). */
    u_ptes[0] = oa_local_pte(OA_POOL_SIZE);
    su = vidmm_update(0, 0x8u, 0, 1u, U_LEAF_VA, x, &proc, vidmm_table_page, 0);
    t = twin_of(U_LEAF_PA, &proc);
    /* Client UPDATE refusal takes the drop/not-established exit (leaf stays invalid, process marked). */
    CHECK(NT_SUCCESS(si) && NT_SUCCESS(su) && t != NULL &&
              twin_get(t, 0) == 0u && page_get(vidmm_table_page, 0) == 0u &&
              process_marks(&d) > 0,
          "out-of-range local PTE is refused and never written valid (0x%08x 0x%08x, leaf 0x%llx, marks %ld)",
          si, su, t ? (unsigned long long)twin_get(t, 0) : 0ull, (long)process_marks(&d));
}

/* OA4: AgxwTwinEntriesResolveLocked keeps valid local-segment leaves on G17
 * ONLY when G17LocalPoolReady is set (and authority matches on rebuild);
 * rejects local leaves when G17LocalPoolReady == 0 (16-resource legacy) or
 * when authority mismatches (S5). */
static void oa4_twin_rebuild_local_leaves(void)
{
    volatile LONG64 twin[4], auth[4];
    uint64_t leaf_ok, leaf_oob;
    ULONG inv_ready_match, inv_ready_mismatch, inv_ready_copy, inv_legacy;

    begin("OA", "oa4_twin_rebuild_local_leaves");
    oa_enable_g17_local_pool();
    leaf_ok = (OA_POOL_BASE + UINT64_C(0x200000)) | 1u;
    leaf_oob = (OA_POOL_BASE + OA_POOL_SIZE) | 1u;

    /* 1. G17LocalPoolReady == 1, rebuild with matching authority: in-pool kept, OOB invalidated. */
    memset((void *)twin, 0, sizeof(twin));
    memset((void *)auth, 0, sizeof(auth));
    twin[0] = (LONG64)leaf_ok;
    twin[1] = (LONG64)leaf_oob;
    auth[0] = (LONG64)leaf_ok;
    auth[1] = (LONG64)leaf_oob;
    inv_ready_match = AgxwTwinEntriesResolveLocked(&A, twin, 4u, 0u, &proc, TRUE, auth);
    int ok_match = (inv_ready_match == 1u && (uint64_t)twin[0] == leaf_ok && twin[1] == 0);

    /* 2. G17LocalPoolReady == 1, rebuild with mismatched/NULL authority: invalidated (S5!). */
    memset((void *)twin, 0, sizeof(twin));
    twin[0] = (LONG64)leaf_ok;
    inv_ready_mismatch = AgxwTwinEntriesResolveLocked(&A, twin, 4u, 0u, &proc, TRUE, NULL);
    int ok_mismatch = (inv_ready_mismatch == 1u && twin[0] == 0);

    /* 3. G17LocalPoolReady == 1, COPY (AuthorityRequired == FALSE): in-pool kept! */
    memset((void *)twin, 0, sizeof(twin));
    twin[0] = (LONG64)leaf_ok;
    inv_ready_copy = AgxwTwinEntriesResolveLocked(&A, twin, 4u, 0u, &proc, FALSE, NULL);
    int ok_copy = (inv_ready_copy == 0u && (uint64_t)twin[0] == leaf_ok);

    /* 4. Legacy 16-resource (G17LocalPoolReady == 0): local leaf invalidated even on COPY! */
    A.G17LocalPoolReady = 0;
    memset((void *)twin, 0, sizeof(twin));
    twin[0] = (LONG64)leaf_ok;
    inv_legacy = AgxwTwinEntriesResolveLocked(&A, twin, 4u, 0u, &proc, FALSE, NULL);
    int ok_legacy = (inv_legacy == 1u && twin[0] == 0);

    CHECK(ok_match && ok_mismatch && ok_copy && ok_legacy,
          "G17 twin resolve honors G17LocalPoolReady + S5 authority (match %d, mismatch %d, copy %d, legacy %d)",
          ok_match, ok_mismatch, ok_copy, ok_legacy);
}

/* OA5: VIRTUAL_TRANSFER and VIRTUAL_FILL on G17 dispatch to real local
 * Memory.c handlers ONLY when G17LocalPoolReady == 1 AND allocation is
 * native_local; aperture allocations and 16-resource legacy keep aperture path. */
static void oa5_virtual_transfer_fill_dispatch_g17_local(void)
{
    HANDLE x = (HANDLE)0x2105, y = (HANDLE)0x2106;
    NTSTATUS s_local_t, s_local_f, s_ap_t, s_leg_t;
    unsigned local_after_local, local_after_ap, local_after_leg;
    int ok;

    begin("OA", "oa5_virtual_transfer_fill_dispatch_g17_local");
    ok = v_tables(x, y);
    oa_enable_g17_local_pool();

    /* Local allocation + G17LocalPoolReady == 1 -> routes to Memory.c local virtual ops! */
    model.native_local = TRUE;
    s_local_t = v_transfer(y, 0, 16384u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
    s_local_f = v_fill(y, 0, 16384u, 0x11223344u, U_LEAF_VA + 16384u);
    local_after_local = model.local_virtual_ops;

    /* Aperture allocation + G17LocalPoolReady == 1 -> stays on aperture op! */
    model.native_local = FALSE;
    s_ap_t = v_transfer(y, 0, 16384u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
    local_after_ap = model.local_virtual_ops;

    /* 16-resource legacy (G17LocalPoolReady == 0) -> NEVER routes to local virtual ops! */
    A.G17LocalPoolReady = 0;
    model.native_local = TRUE;
    s_leg_t = v_transfer(y, 0, 16384u, U_LEAF_VA + 16384u, U_LEAF_VA + 32768u);
    local_after_leg = model.local_virtual_ops;

    CHECK(ok && NT_SUCCESS(s_local_t) && NT_SUCCESS(s_local_f) &&
              NT_SUCCESS(s_ap_t) && NT_SUCCESS(s_leg_t) &&
              local_after_local == 2u && local_after_ap == 2u &&
              local_after_leg == 2u && model.frame_ops > 0u,
          "G17 VIRTUAL dispatch routes local allocs to local ops only when pool ready "
          "(local_ops %u/%u/%u, frame_ops %u, statuses 0x%08x 0x%08x 0x%08x 0x%08x)",
          local_after_local, local_after_ap, local_after_leg, model.frame_ops,
          s_local_t, s_local_f, s_ap_t, s_leg_t);
}

/* OA6: DXGK_OPERATION_FILL and DXGK_OPERATION_DISCARD_CONTENT dispatch to
 * AgxwMemoryPagingFillLocked and AgxwMemoryPagingDiscardContentLocked. */
static void oa6_fill_and_discard_dispatch(void)
{
    DXGKARG_BUILDPAGINGBUFFER a;
    NTSTATUS sf, sd;

    begin("OA", "oa6_fill_and_discard_dispatch");
    oa_enable_g17_local_pool();
    memset(&a, 0, sizeof(a));
    a.Operation = DXGK_OPERATION_FILL;
    a.Fill.hAllocation = (HANDLE)0x2107;
    a.Fill.FillSize = 65536u;
    a.Fill.FillPattern = 0xdeadbeefu;
    a.Fill.Destination.SegmentId = AGXW_SEGMENT_LOCAL;
    a.Fill.Destination.SegmentAddress.QuadPart = (LONGLONG)OA_POOL_BASE;
    sf = paging(&a);

    memset(&a, 0, sizeof(a));
    a.Operation = DXGK_OPERATION_DISCARD_CONTENT;
    a.DiscardContent.hAllocation = (HANDLE)0x2107;
    a.DiscardContent.SegmentId = AGXW_SEGMENT_LOCAL;
    a.DiscardContent.SegmentAddress.QuadPart = (LONGLONG)OA_POOL_BASE;
    sd = paging(&a);

    CHECK(NT_SUCCESS(sf) && NT_SUCCESS(sd) &&
              model.local_fill_ops == 1u && model.local_discard_ops == 1u,
          "FILL and DISCARD_CONTENT dispatch to Memory.c handlers (0x%08x 0x%08x, fill %u, discard %u)",
          sf, sd, model.local_fill_ops, model.local_discard_ops);
}

static void cases_option_a(void)
{
    oa1_update_local_64k_direct();
    oa2_update_local_4k_coalesce();
    oa3_update_local_out_of_range();
    oa4_twin_rebuild_local_leaves();
    oa5_virtual_transfer_fill_dispatch_g17_local();
    oa6_fill_and_discard_dispatch();
}
