/* SPDX-License-Identifier: MIT */
/* Delta reader at 22fd4848 (scratch only, not in the repository): C2 through
 * UPDATE's own table resolution. AgxwPrepareTableEntries resolves a valid
 * aperture-segment table pointer through AgxwNormalizeDxgkPteLocked ->
 * AgxwResolveGpuPhysicalAddressLocked(AGXW_RESOLVE_TABLE, hProcess), whose
 * lookup (AgxwFindPageTableShadowByCanonicalPhysicalLocked) returns the
 * process's own twin or, failing that, an unowned one; nothing claims or
 * zeroes it. The segment-0 path prepares (claims and zeroes) instead. */

#define R_U_PA UINT64_C(0x3e000000) /* a table page whose twin is the paging process's (no process) */
#define R_U_AP 40000u               /* its four pages in the aperture, allocationless (a page-table allocation) */

static uint8_t r_u_page[16384] __attribute__((aligned(16384)));   /* VidMm's CPU alias of R_U_PA */

/* The paging process's table U, mapped, with one leaf naming x's first frame
 * (its summary bit recorded, as every writer records it). */
static PAGXW_PAGE_TABLE_SHADOW r_unowned_leaf(HANDLE x, NTSTATUS *s, uint64_t *xe)
{
    PFN_NUMBER upfns[4];
    PAGXW_PAGE_TABLE_SHADOW u;

    b2_world();
    for (unsigned i = 0; i < 4u; i++)
        upfns[i] = (PFN_NUMBER)((R_U_PA >> PAGE_SHIFT) + i);
    s[0] = vidmm_map(NULL, NULL, R_U_AP, 4, 0, upfns);
    u = make_twin(R_U_PA, NULL, 0);
    model_add_allocation(x);
    s[1] = vidmm_map(&dev, x, 20000, 4, 0, NULL);
    *xe = ((uint64_t)backing_pfn((uintptr_t)x, 0) << PAGE_SHIFT) | 0x3u;
    if (u != NULL) {
        twin_set(u, 0, *xe);
        u->LeafFrameBloom |= AgxwFrameBloomBit(AgxwUatEntryFrame(*xe));
        u->TableLevel = 0u;
        u->TableUnit = 1u;
    }
    return u;
}

/* B's directory (U_DIR_PA) gets entry 3 = U, by aperture offset or by segment 0. */
static NTSTATUS r_b_dir_names_u(BOOLEAN aperture)
{
    memset(vidmm_table_page3, 0, sizeof(vidmm_table_page3));
    model_add_cpu_page(vidmm_table_page3, U_DIR_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = aperture ? table_pte(AGXW_SEGMENT_APERTURE, (uint64_t)R_U_AP * PAGE_SIZE) : table_pte(0, R_U_PA);
    return vidmm_update(1, 0x0u, 3u, 1u, 0, NULL, &proc, vidmm_table_page3, 0);
}

static uint8_t r_d2_page[16384] __attribute__((aligned(16384)));  /* VidMm's CPU alias of B's second directory */
#define R_D2_PA UINT64_C(0x3e100000)
#define R_D_AP 41000u

/* R4: B's directory D (level 1, naming B's leaf) is named by B's other
 * directory D2 as a leaf table (level 0), by aperture offset. The segment-0
 * path zeroes a child found at another level (Paging.c 5345-5359); this one? */
static void r_level_case(void)
{
    HANDLE x = (HANDLE)0x1401;
    PAGXW_PAGE_TABLE_SHADOW lt, dt, d2;
    PFN_NUMBER dpfns[4];
    NTSTATUS s[6];
    uint64_t d3 = 0;

    begin("B", "reader_level_aperture_pointer_not_zeroed");
    b2_world();
    model_add_allocation(x);
    s[0] = vidmm_map(&dev, x, 20000, 4, 0, NULL);
    lt = u_leaf_mapped(x, 20000, &s[1], &s[2]);
    for (unsigned i = 0; i < 4u; i++)
        dpfns[i] = (PFN_NUMBER)((U_DIR_PA >> PAGE_SHIFT) + i);
    s[3] = vidmm_map(NULL, NULL, R_D_AP, 4, 0, dpfns);
    memset(vidmm_table_page3, 0, sizeof(vidmm_table_page3));
    model_add_cpu_page(vidmm_table_page3, U_DIR_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(0, U_LEAF_PA);
    s[4] = vidmm_update(1, 0x0u, 3u, 1u, 0, NULL, &proc, vidmm_table_page3, 0);
    dt = twin_of(U_DIR_PA, &proc);
    d3 = dt ? twin_get(dt, 3) : 0u;
    memset(r_d2_page, 0, sizeof(r_d2_page));
    model_add_cpu_page(r_d2_page, R_D2_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(AGXW_SEGMENT_APERTURE, (uint64_t)R_D_AP * PAGE_SIZE);
    s[5] = vidmm_update(1, 0x0u, 5u, 1u, 0, NULL, &proc, r_d2_page, 0);
    d2 = twin_of(R_D2_PA, &proc);
    CHECK(all_success(s, 6) && lt != NULL && dt != NULL && d2 != NULL &&
              table_entry_names(d3, (uint64_t)lt->HardwarePhysicalAddress.QuadPart) &&
              (!table_entry_names(twin_get(d2, 5), (uint64_t)dt->HardwarePhysicalAddress.QuadPart) ||
               twin_get(dt, 3) == 0u),
          "C1(a) wanted: a directory twin named as a leaf table is zeroed first, or the pointer refused (D2[5] "
          "0x%llx, D at 0x%llx level %u unit %u, D[3] 0x%llx names B's leaf twin 0x%llx)",
          d2 ? (unsigned long long)twin_get(d2, 5) : 0ull,
          dt ? (unsigned long long)dt->HardwarePhysicalAddress.QuadPart : 0ull, dt ? dt->TableLevel : 0u,
          dt ? dt->TableUnit : 0u, dt ? (unsigned long long)twin_get(dt, 3) : 0ull,
          lt ? (unsigned long long)lt->HardwarePhysicalAddress.QuadPart : 0ull);
}

static void r_level_zero_no_flush(void);
static void r_leaf_as_directory(void);
static void cases_boot2_second(void);
static void cases_boot2_reader(void)
{
    r_level_case();
    r_level_zero_no_flush();
    r_leaf_as_directory();
    cases_boot2_second();
    {
    HANDLE x = (HANDLE)0x1401;
    PAGXW_PAGE_TABLE_SHADOW u, dt;
    NTSTATUS s[4];
    uint64_t xe = 0;
    ULONG d = 0;
    LONG marks;

    /* R0, the control: a segment-0 pointer claims and zeroes U for B. */
    begin("B", "reader_c2_segment0_pointer_claims");
    u = r_unowned_leaf(x, s, &xe);
    s[2] = r_b_dir_names_u(FALSE);
    dt = twin_of(U_DIR_PA, &proc);
    CHECK(all_success(s, 3) && u != NULL && dt != NULL &&
              table_entry_names(twin_get(dt, 3), (uint64_t)u->HardwarePhysicalAddress.QuadPart) &&
              u->OwnerProcess == &proc && twin_get(u, 0) == 0u,
          "control: a segment-0 pointer to U claims it for B and zeroes it (entry 0x%llx, U owner %p, U[0] 0x%llx)",
          dt ? (unsigned long long)twin_get(dt, 3) : 0ull, u ? (void *)u->OwnerProcess : NULL,
          u ? (unsigned long long)twin_get(u, 0) : 0ull);

    /* R1: the same pointer by aperture offset (how VidMm names a mapped table). */
    begin("B", "reader_c2_aperture_pointer_unowned");
    u = r_unowned_leaf(x, s, &xe);
    s[2] = r_b_dir_names_u(TRUE);
    dt = twin_of(U_DIR_PA, &proc);
    CHECK(all_success(s, 3) && u != NULL && dt != NULL &&
              !table_entry_names(twin_get(dt, 3), (uint64_t)u->HardwarePhysicalAddress.QuadPart),
          "C2 wanted: B's directory never names the unowned twin U (entry 0x%llx, U at 0x%llx, U owner %p, U[0] "
          "0x%llx = x's frame %d, refused %ld)",
          dt ? (unsigned long long)twin_get(dt, 3) : 0ull,
          u ? (unsigned long long)u->HardwarePhysicalAddress.QuadPart : 0ull, u ? (void *)u->OwnerProcess : NULL,
          u ? (unsigned long long)twin_get(u, 0) : 0ull, u ? twin_get(u, 0) == xe : 0,
          (long)A.PagingUnownedTwinRefused);

    /* R1b: the recycle. The paging process's table allocation is unmapped
     * (U detached, kept: an unowned twin is never released), and its pages are
     * mapped again elsewhere for B's new table allocation (the MAP rebinds U,
     * AgxwBindProvisionalPageTableShadowsLocked). B's parent names it first. */
    begin("B", "reader_c2_recycled_page_unowned");
    u = r_unowned_leaf(x, s, &xe);
    {
        PFN_NUMBER upfns[4];
        NTSTATUS r[3];

        twin_set(u, 0, 0u);      /* VidMm emptied its table before freeing it */
        twin_set(u, 9, UINT64_C(0x3f000003));   /* a stale paging-process entry outside the aperture */
        r[0] = vidmm_unmap(NULL, NULL, R_U_AP, 4);
        for (unsigned i = 0; i < 4u; i++)
            upfns[i] = (PFN_NUMBER)((R_U_PA >> PAGE_SHIFT) + i);
        r[1] = vidmm_map(NULL, NULL, 45000, 4, 0, upfns);
        memset(vidmm_table_page3, 0, sizeof(vidmm_table_page3));
        model_add_cpu_page(vidmm_table_page3, U_DIR_PA);
        memset(u_ptes, 0, sizeof(u_ptes));
        u_ptes[0] = table_pte(AGXW_SEGMENT_APERTURE, (uint64_t)45000 * PAGE_SIZE);
        r[2] = vidmm_update(1, 0x0u, 3u, 1u, 0, NULL, &proc, vidmm_table_page3, 0);
        dt = twin_of(U_DIR_PA, &proc);
        CHECK(all_success(r, 3) && u != NULL && dt != NULL &&
                  !table_entry_names(twin_get(dt, 3), (uint64_t)u->HardwarePhysicalAddress.QuadPart),
              "C2 wanted: after the recycle B's directory never names the paging process's twin (entry 0x%llx, U "
              "at 0x%llx bound %d at %zu, U owner %p, U[9] 0x%llx)",
              dt ? (unsigned long long)twin_get(dt, 3) : 0ull,
              u ? (unsigned long long)u->HardwarePhysicalAddress.QuadPart : 0ull, u ? (int)u->BackingBound : 0,
              u ? (size_t)u->BackingAperturePage : (size_t)0, u ? (void *)u->OwnerProcess : NULL,
              u ? (unsigned long long)twin_get(u, 9) : 0ull);
    }

    /* R2, leg (b): B walked with work in flight; x unmapped. U's leaf is the
     * only one naming x's frame. MB1 waits; this one? */
    begin("A", "reader_c2_aperture_unmap_skips_walked");
    u = r_unowned_leaf(x, s, &xe);
    s[2] = r_b_dir_names_u(TRUE);
    b2_walked(TRUE, 5u);
    s[3] = vidmm_unmap(&dev, x, 20000, 4);
    marks = process_marks(&d);
    CHECK(all_success(s, 4) && u != NULL && (model.delays >= 5u || marks >= 1),
          "case B/A wanted: the unmap of a frame a walked B's tree names (through U) waits or marks B (U[0] 0x%llx, "
          "delays %u, walked waits %ld, B marks %ld, flushes %u)",
          u ? (unsigned long long)twin_get(u, 0) : 0ull, model.delays, (long)A.PagingWalkedWaits, (long)marks,
          model.g17_flush_notes);

    /* R3, leg (a): the paging process's UPDATE writes U's valid leaf invalid. */
    begin("A", "reader_c2_aperture_null_update_skips_walked");
    u = r_unowned_leaf(x, s, &xe);
    s[2] = r_b_dir_names_u(TRUE);
    b2_walked(TRUE, 5u);
    memset(r_u_page, 0, sizeof(r_u_page));
    memcpy(r_u_page, &xe, sizeof(xe));
    model_add_cpu_page(r_u_page, R_U_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    s[3] = vidmm_update(0, 0x0u, 0, 4u, U_SYS_VA, NULL, NULL, r_u_page, 0);
    marks = process_marks(&d);
    CHECK(all_success(s, 4) && u != NULL && twin_get(u, 0) == 0u && (model.delays >= 5u || marks >= 1),
          "case B/A wanted: a NULL-process UPDATE that cuts a valid entry a walked B's tree reaches waits or marks "
          "B (0x%08x, U[0] 0x%llx, delays %u, B marks %ld, flushes %u)",
          s[3], u ? (unsigned long long)twin_get(u, 0) : 0ull, model.delays, (long)marks, model.g17_flush_notes);
}
    }

/* R5 (beside M3): the segment-0 path's level-change zeroing (Paging.c
 * 5355-5358) discards AgxwTwinZeroForNewUseLocked's count, so it is not in
 * ChangedValid: no invalidate at the commit when nothing else changed. */
static void r_level_zero_no_flush(void)
{
    HANDLE x = (HANDLE)0x1401;
    PAGXW_PAGE_TABLE_SHADOW lt, dt;
    NTSTATUS s[5];
    uint64_t d3;
    unsigned f;
    LONG zl, marks;
    ULONG d = 0;

    begin("A", "reader_m3_level_zero_counts_as_change");
    b2_world();
    model_add_allocation(x);
    s[0] = vidmm_map(&dev, x, 20000, 4, 0, NULL);
    lt = u_leaf_mapped(x, 20000, &s[1], &s[2]);
    memset(vidmm_table_page3, 0, sizeof(vidmm_table_page3));
    model_add_cpu_page(vidmm_table_page3, U_DIR_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(0, U_LEAF_PA);
    s[3] = vidmm_update(1, 0x0u, 3u, 1u, 0, NULL, &proc, vidmm_table_page3, 0);
    dt = twin_of(U_DIR_PA, &proc);
    d3 = dt ? twin_get(dt, 3) : 0u;
    b2_walked(FALSE, 0u); /* was b2_walked(TRUE, 0u): in the model 0 means the job never retires, so case B's wait takes the GPU off before the level change, and no invalidate is issued after the off, by design; walked and idle instead (the coordinator's ruling of 21 November). The original setup is b2_r3_m1_level_zero_walked_inflight_off. */
    f = model.g17_flush_notes;
    zl = A.PagingTwinReuseZeroedLevel;
    memset(r_d2_page, 0, sizeof(r_d2_page));
    model_add_cpu_page(r_d2_page, R_D2_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(0, U_DIR_PA);           /* D named as a leaf table: found at level 1, zeroed */
    s[4] = vidmm_update(1, 0x0u, 5u, 1u, 0, NULL, &proc, r_d2_page, 0);
    marks = process_marks(&d);
    CHECK(all_success(s, 5) && lt != NULL && dt != NULL &&
              table_entry_names(d3, (uint64_t)lt->HardwarePhysicalAddress.QuadPart) && twin_get(dt, 3) == 0u &&
              A.PagingTwinReuseZeroedLevel == zl + 1 && model.g17_flush_notes > f &&
              A.PagingWalkedChanges >= 1 && marks == 0,
          "M3 wanted (R3 lifted): a found twin zeroed for a change of level (segment-0 path) ends with the "
          "invalidate and walked-change count without marking B (D[3] 0x%llx -> 0x%llx, zeroed-level %ld -> %ld, "
          "flushes %u -> %u, walked %ld, B marks %ld)",
          (unsigned long long)d3, dt ? (unsigned long long)twin_get(dt, 3) : 0ull, (long)zl,
          (long)A.PagingTwinReuseZeroedLevel, f, model.g17_flush_notes, (long)A.PagingWalkedChanges, (long)marks);
}

/* R6: the other direction. B's leaf twin L (naming x's frame) is named by
 * B's root (level 2) as a level-1 directory, by aperture offset. */
static uint8_t r_root_page[16384] __attribute__((aligned(16384)));
#define R_ROOT_PA UINT64_C(0x3e200000)
static void r_leaf_as_directory(void)
{
    HANDLE x = (HANDLE)0x1401;
    PAGXW_PAGE_TABLE_SHADOW lt, rt;
    PFN_NUMBER lpfns[4];
    NTSTATUS s[5];

    begin("B", "reader_level_leaf_named_as_directory");
    b2_world();
    model_add_allocation(x);
    s[0] = vidmm_map(&dev, x, 20000, 4, 0, NULL);
    lt = u_leaf_mapped(x, 20000, &s[1], &s[2]);
    for (unsigned i = 0; i < 4u; i++)
        lpfns[i] = (PFN_NUMBER)((U_LEAF_PA >> PAGE_SHIFT) + i);
    s[3] = vidmm_map(NULL, NULL, 42000, 4, 0, lpfns);
    memset(r_root_page, 0, sizeof(r_root_page));
    model_add_cpu_page(r_root_page, R_ROOT_PA);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = table_pte(AGXW_SEGMENT_APERTURE, (uint64_t)42000 * PAGE_SIZE);
    s[4] = vidmm_update(2, 0x2u, 0u, 1u, 0, NULL, &proc, r_root_page, 0);
    rt = twin_of(R_ROOT_PA, &proc);
    CHECK(lt != NULL && rt != NULL && s[4] == 0 &&
              !(table_entry_names(twin_get(rt, 0), (uint64_t)lt->HardwarePhysicalAddress.QuadPart) &&
                twin_get(lt, 0) != 0u),
          "C1(a) wanted: B's leaf twin, holding x's page, is never B's root's level-1 table unzeroed (0x%08x 0x%08x "
          "0x%08x 0x%08x 0x%08x, root[0] 0x%llx, L at 0x%llx level %u, L[0] 0x%llx, root recorded 0x%llx)",
          s[0], s[1], s[2], s[3], s[4], rt ? (unsigned long long)twin_get(rt, 0) : 0ull,
          lt ? (unsigned long long)lt->HardwarePhysicalAddress.QuadPart : 0ull, lt ? lt->TableLevel : 0u,
          lt ? (unsigned long long)twin_get(lt, 0) : 0ull, (unsigned long long)proc.RootPhysicalAddress);
}

/* C2 round 4 (N-1..N-4, from reader-cases-df9d4936.c): ordinary compositor
 * churn sequences that must not falsely mark or enter hole state. */
static uint8_t s2_page_a[16384] __attribute__((aligned(16384)));
static uint8_t s2_page_b[16384] __attribute__((aligned(16384)));
static uint8_t s2_page_c[16384] __attribute__((aligned(16384)));
#define S2_D2_PA UINT64_C(0x3e500000)
#define S2_R1_PA UINT64_C(0x3e600000)
#define S2_R2_PA UINT64_C(0x3e700000)
#define S2_L2_PA UINT64_C(0x3e800000)
#define S2_S_PA  UINT64_C(0x3e900000)
#define S2_Y_PA  UINT64_C(0x3ea00000)

static DXGK_PTE s2_invalid(void)
{
    DXGK_PTE p;
    memset(&p, 0, sizeof(p));
    return p;
}

static void s2_stale_parent_level_change(void)
{
    PAGXW_PAGE_TABLE_SHADOW lt, dt, d2;
    NTSTATUS s[6];
    ULONG d = 0;
    LONG marks;
    LONG unnamed;

    begin("B", "second_stale_parent_marks_on_level_change");
    b2_world();
    s[0] = r3_table(0, vidmm_table_page, U_LEAF_PA, &proc, U_LEAF_VA);
    lt = twin_of(U_LEAF_PA, &proc);
    s[1] = r3_table(1, vidmm_table_page3, U_DIR_PA, &proc, 0);
    s[2] = r3_name(1, vidmm_table_page3, &proc, 3, table_pte(0, U_LEAF_PA));
    dt = twin_of(U_DIR_PA, &proc);
    memcpy(s2_page_a, vidmm_table_page3, sizeof(s2_page_a));
    model_add_cpu_page(s2_page_a, S2_D2_PA);
    s[3] = r3_name(1, s2_page_a, &proc, 3, table_pte(0, U_LEAF_PA));
    d2 = twin_of(S2_D2_PA, &proc);
    s[4] = r3_name(1, s2_page_a, &proc, 3, s2_invalid());
    s[5] = r3_table(1, vidmm_table_page, U_LEAF_PA, &proc, 0);
    marks = process_marks(&d);
    unnamed = A.PagingUnnamedLevel;
    CHECK(all_success(s, 6) && lt != NULL && dt != NULL && d2 != NULL && marks == 0,
          "N-1: a page reused at another level after its parent moved marks nobody (D[3] 0x%llx, D'[3] 0x%llx, "
          "L level %u, un-named %ld, B marks %ld detail %lu)",
          dt ? (unsigned long long)twin_get(dt, 3) : 0ull, d2 ? (unsigned long long)twin_get(d2, 3) : 0ull,
          lt ? lt->TableLevel : 0u, (long)unnamed, (long)marks, (unsigned long)d);
}

static void s2_old_root_reused(void)
{
    PAGXW_PAGE_TABLE_SHADOW r1, r2;
    NTSTATUS s[5];
    ULONG d = 0;
    LONG marks;

    begin("B", "second_old_root_page_reused_as_directory");
    b2_world();
    s[0] = r3_table(2, s2_page_a, S2_R1_PA, &proc, 0);
    r1 = twin_of(S2_R1_PA, &proc);
    s[1] = r3_table(2, s2_page_b, S2_R2_PA, &proc, 0);
    r2 = twin_of(S2_R2_PA, &proc);
    s[2] = r3_table(1, s2_page_a, S2_R1_PA, &proc, 0);
    s[3] = r3_name(2, s2_page_b, &proc, 0, table_pte(0, S2_R1_PA));
    marks = process_marks(&d);
    CHECK(all_success(s, 4) && r1 != NULL && r2 != NULL &&
              proc.RootPhysicalAddress == (uint64_t)r2->HardwarePhysicalAddress.QuadPart &&
              table_entry_names(twin_get(r2, 0), (uint64_t)r1->HardwarePhysicalAddress.QuadPart) && marks == 0,
          "N-2: the old root's page, now a directory of B, is admitted under the new root, nobody marked "
          "(root 0x%llx = R2 %d, R1 RootOwner %p level %u unit %u, R2[0] 0x%llx, refused root %ld, B marks %ld detail %lu)",
          (unsigned long long)proc.RootPhysicalAddress,
          r2 ? proc.RootPhysicalAddress == (uint64_t)r2->HardwarePhysicalAddress.QuadPart : 0,
          r1 ? (void *)r1->RootOwner : NULL, r1 ? r1->TableLevel : 0u, r1 ? r1->TableUnit : 0u,
          r2 ? (unsigned long long)twin_get(r2, 0) : 0ull, (long)A.PagingTableRefusedRoot, (long)marks,
          (unsigned long)d);
}

static void s2_rule_d_stale_canonical(void)
{
    PAGXW_PAGE_TABLE_SHADOW lt;
    PFN_NUMBER p[4];
    NTSTATUS s[4];
    ULONG d = 0;
    LONG marks_stale, marks_fresh;

    begin("B", "second_rule_d_stale_canonical_marks");
    b2_world();
    s[0] = r3_table(0, vidmm_table_page, U_LEAF_PA, &proc, U_LEAF_VA);
    lt = twin_of(U_LEAF_PA, &proc);
    s[1] = r3_table(0, s2_page_a, S2_L2_PA, &proc, U_LEAF_VA + UINT64_C(0x2000000));
    r3_pfns(U_LEAF_PA, p);
    s[2] = vidmm_map(NULL, NULL, 50000, 4, 0, p);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = aperture_pte(50000);
    s[3] = vidmm_update(0, 0x2u, 0u, 1u, U_LEAF_VA + UINT64_C(0x2000000), NULL, &proc, s2_page_a, 0);
    marks_stale = process_marks(&d);
    CHECK(all_success(s, 4) && lt != NULL && marks_stale == 0,
          "N-3: a one-page allocationless InitialUpdate on a page a stale twin once used marks nobody (0x%08x, "
          "B marks %ld detail %lu, leaf[0] 0x%llx)",
          s[3], (long)marks_stale, (unsigned long)d, (unsigned long long)page_get(s2_page_a, 0));

    begin("B", "second_rule_d_fresh_page_control");
    b2_world();
    s[0] = r3_table(0, vidmm_table_page, U_LEAF_PA, &proc, U_LEAF_VA);
    s[1] = r3_table(0, s2_page_a, S2_L2_PA, &proc, U_LEAF_VA + UINT64_C(0x2000000));
    r3_pfns(S2_Y_PA, p);
    s[2] = vidmm_map(NULL, NULL, 50100, 4, 0, p);
    memset(u_ptes, 0, sizeof(u_ptes));
    u_ptes[0] = aperture_pte(50100);
    s[3] = vidmm_update(0, 0x2u, 0u, 1u, U_LEAF_VA + UINT64_C(0x2000000), NULL, &proc, s2_page_a, 0);
    marks_fresh = process_marks(&d);
    CHECK(all_success(s, 4) && marks_fresh == 0,
          "N-3 control: the same shape on a fresh page (0x%08x, B marks %ld detail %lu)", s[3], (long)marks_fresh,
          (unsigned long)d);
}

static void s2_system_names_client_then_level(void)
{
    PAGXW_PAGE_TABLE_SHADOW lt, st;
    NTSTATUS s[5];
    LONG hole_before;

    begin("B", "second_system_named_client_level_change_hole");
    b2_world();
    s[0] = r3_table(0, vidmm_table_page, U_LEAF_PA, &proc, U_LEAF_VA);
    lt = twin_of(U_LEAF_PA, &proc);
    s[1] = r3_map_table(U_LEAF_PA, 46000);
    s[2] = r3_table(1, s2_page_c, S2_S_PA, NULL, 0);
    s[3] = r3_name(1, s2_page_c, NULL, 2, r3_ap(46000));
    st = twin_of(S2_S_PA, NULL);
    hole_before = A.PagingSystemNotEstablished;
    s[4] = r3_table(1, vidmm_table_page, U_LEAF_PA, &proc, 0);
    CHECK(all_success(s, 5) && lt != NULL && st != NULL &&
              A.PagingSystemNotEstablished == hole_before,
          "N-4: B's ordinary reuse of its own table page at another level sets no hole state (S[2] 0x%llx, "
          "hole %ld -> %ld, un-named level %ld)",
          st ? (unsigned long long)twin_get(st, 2) : 0ull, (long)hole_before, (long)A.PagingSystemNotEstablished,
          (long)A.PagingUnnamedLevel);
}

static void cases_boot2_second(void)
{
    s2_stale_parent_level_change();
    s2_old_root_reused();
    s2_rule_d_stale_canonical();
    s2_system_names_client_then_level();
}
