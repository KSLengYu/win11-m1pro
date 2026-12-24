/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramApfs.c - Portable zero-allocation GPT + APFS Volume Group scanner.
 */

#include "AppleNvramApfs.h"

#define APFS_NX_MAGIC            0x4253584eu /* 'NXSB' */
#define APFS_VSB_MAGIC           0x42535041u /* 'APSB' */
#define APFS_MAX_BLOCK_SIZE      65536u
#define APFS_MAX_FS_OIDS         100u
#define APFS_MAX_XP_SCAN         4096u
#define APFS_MAX_BTREE_DEPTH     8u
#define APFS_VOL_ROLE_SYSTEM     1u

#define BT_NODE_FLAG_ROOT        0x0001u
#define BT_NODE_FLAG_FIXED_KV    0x0004u
#define BT_NODE_HDR_SIZE         56u
#define BT_INFO_SIZE             40u
#define BT_KVOFF_SIZE            4u

/* GPT APFS container type GUID: 7C3457EF-0000-11AA-AA11-00306543ECAC (little-endian mixed) */
static const uint8_t kGptApfsTypeGuid[16] = {
    0xefu, 0x57u, 0x34u, 0x7cu,
    0x00u, 0x00u,
    0xaau, 0x11u,
    0xaau, 0x11u,
    0x00u, 0x30u, 0x65u, 0x43u, 0xecu, 0xacu
};

static void
ApfsZero(void *Ptr, size_t Len)
{
    uint8_t *b = (uint8_t *)Ptr;
    for (size_t i = 0; i < Len; ++i)
        b[i] = 0u;
}

static void
ApfsCopy(void *Dst, const void *Src, size_t Len)
{
    uint8_t *d = (uint8_t *)Dst;
    const uint8_t *s = (const uint8_t *)Src;
    for (size_t i = 0; i < Len; ++i)
        d[i] = s[i];
}

static int
ApfsMemEq(const uint8_t *A, const uint8_t *B, size_t Len)
{
    for (size_t i = 0; i < Len; ++i) {
        if (A[i] != B[i])
            return 0;
    }
    return 1;
}

static int
ApfsIsNil16(const uint8_t U[16])
{
    for (unsigned i = 0u; i < 16u; ++i) {
        if (U[i] != 0u)
            return 0;
    }
    return 1;
}

static uint16_t
ApfsRd16(const uint8_t *P)
{
    return (uint16_t)((uint16_t)P[0] | ((uint16_t)P[1] << 8));
}

static uint32_t
ApfsRd32(const uint8_t *P)
{
    return (uint32_t)P[0] |
           ((uint32_t)P[1] << 8) |
           ((uint32_t)P[2] << 16) |
           ((uint32_t)P[3] << 24);
}

static uint64_t
ApfsRd64(const uint8_t *P)
{
    return (uint64_t)ApfsRd32(P) | ((uint64_t)ApfsRd32(P + 4) << 32);
}

static void
ApfsFormatUuidUpper(const uint8_t U[16], char Out[37])
{
    static const char kHex[] = "0123456789ABCDEF";
    uint32_t pos = 0u;
    for (uint32_t i = 0u; i < 16u; ++i) {
        if (i == 4u || i == 6u || i == 8u || i == 10u)
            Out[pos++] = '-';
        Out[pos++] = kHex[(U[i] >> 4) & 0xfu];
        Out[pos++] = kHex[U[i] & 0xfu];
    }
    Out[pos] = '\0';
}

static void
ApfsAppendStr(char *Dst, size_t Cap, size_t *Pos, const char *Src)
{
    while (*Src != '\0' && (*Pos + 1u) < Cap) {
        Dst[(*Pos)++] = *Src++;
    }
    Dst[*Pos] = '\0';
}

static void
ApfsBuildBootString(APPLE_APFS_BOOT_CANDIDATE *Cand)
{
    size_t pos = 0u;
    Cand->BootString[0] = '\0';
    ApfsAppendStr(Cand->BootString, sizeof(Cand->BootString), &pos,
                  "EF57347C-0000-AA11-AA11-00306543ECAC:");
    ApfsAppendStr(Cand->BootString, sizeof(Cand->BootString), &pos, Cand->PartUuidStr);
    ApfsAppendStr(Cand->BootString, sizeof(Cand->BootString), &pos, ":");
    ApfsAppendStr(Cand->BootString, sizeof(Cand->BootString), &pos, Cand->VgUuidStr);
}

static int
ApfsValidBlockSize(uint32_t Bs)
{
    return (Bs == 4096u || Bs == 8192u || Bs == 16384u || Bs == 32768u || Bs == 65536u);
}

static int
ApfsReadBlockChecked(
    APPLE_APFS_READ_BLOCK ReadFn,
    void *Context,
    uint64_t PartOffset,
    uint64_t PartSize,
    uint64_t BlockIndex,
    uint32_t BlockSize,
    uint8_t *Buf
    )
{
    uint64_t relOff;
    if (BlockIndex > (UINT64_MAX / (uint64_t)BlockSize))
        return 0;
    relOff = BlockIndex * (uint64_t)BlockSize;
    if (relOff > PartSize || (uint64_t)BlockSize > (PartSize - relOff))
        return 0;
    if (PartOffset > UINT64_MAX - relOff)
        return 0;
    return ReadFn(Context, PartOffset + relOff, Buf, BlockSize);
}

/*
 * Iterative OMAP B-tree lookup: returns physical block address for TargetOid
 * with highest ok_xid <= MaxXid. Supports both leaf-only and multi-level trees.
 */
static int
ApfsOmapLookup(
    APPLE_APFS_READ_BLOCK ReadFn,
    void *Context,
    uint64_t PartOffset,
    uint64_t PartSize,
    uint32_t BlockSize,
    uint64_t RootPaddr,
    uint64_t TargetOid,
    uint64_t MaxXid,
    uint64_t *OutPaddr,
    uint8_t *NodeBuf
    )
{
    uint64_t stackPaddr[APFS_MAX_BTREE_DEPTH];
    int sp = 0;
    uint64_t bestXid = 0ULL;
    int found = 0;

    /* Avoid stack bloat: NodeBuf is caller-provided (up to 64 KiB, usually in static/heap). */
    stackPaddr[sp++] = RootPaddr;

    while (sp > 0) {
        uint64_t curPaddr = stackPaddr[--sp];
        uint16_t flags;
        uint16_t level;
        uint32_t nkeys;
        uint16_t tocOff;
        uint16_t tocLen;
        uint32_t keyStart;
        uint32_t valEnd;

        if (!ApfsReadBlockChecked(ReadFn, Context, PartOffset, PartSize,
                                  curPaddr, BlockSize, NodeBuf)) {
            continue;
        }

        flags = ApfsRd16(NodeBuf + 32u);
        level = ApfsRd16(NodeBuf + 34u);
        nkeys = ApfsRd32(NodeBuf + 36u);
        tocOff = ApfsRd16(NodeBuf + 40u);
        tocLen = ApfsRd16(NodeBuf + 42u);

        if ((flags & BT_NODE_FLAG_FIXED_KV) == 0u)
            continue;

        keyStart = (uint32_t)BT_NODE_HDR_SIZE + (uint32_t)tocOff + (uint32_t)tocLen;
        valEnd = BlockSize - (((flags & BT_NODE_FLAG_ROOT) != 0u) ? BT_INFO_SIZE : 0u);
        if (keyStart > valEnd)
            continue;
        if ((uint32_t)BT_NODE_HDR_SIZE + (uint32_t)tocOff > BlockSize ||
            nkeys > (uint32_t)tocLen / BT_KVOFF_SIZE) {
            continue;
        }

        if (level == 0u) {
            for (uint32_t i = 0u; i < nkeys; ++i) {
                uint32_t entryOff = (uint32_t)BT_NODE_HDR_SIZE + (uint32_t)tocOff + i * BT_KVOFF_SIZE;
                uint16_t kRel = ApfsRd16(NodeBuf + entryOff);
                uint16_t vRel = ApfsRd16(NodeBuf + entryOff + 2u);
                uint32_t kOff = keyStart + (uint32_t)kRel;
                uint32_t vOff;
                uint64_t okOid, okXid, ovPaddr;

                if (kOff + 16u > valEnd || (uint32_t)vRel < 16u || (uint32_t)vRel > valEnd)
                    continue;
                vOff = valEnd - (uint32_t)vRel;
                if (vOff + 16u > valEnd)
                    continue;

                okOid = ApfsRd64(NodeBuf + kOff);
                okXid = ApfsRd64(NodeBuf + kOff + 8u);
                if (okOid == TargetOid && okXid <= MaxXid) {
                    ovPaddr = ApfsRd64(NodeBuf + vOff + 8u);
                    if (!found || okXid >= bestXid) {
                        found = 1;
                        bestXid = okXid;
                        *OutPaddr = ovPaddr;
                    }
                }
            }
        } else {
            /*
             * Internal OMAP index node: each key (ok_oid, ok_xid) is the minimum key
             * of its child subtree. Descend into the last child whose min key <= (TargetOid, MaxXid)
             * AND any sibling whose range could overlap TargetOid (handles OID split across children).
             */
            int chosen = -1;
            for (uint32_t i = 0u; i < nkeys; ++i) {
                uint32_t entryOff = (uint32_t)BT_NODE_HDR_SIZE + (uint32_t)tocOff + i * BT_KVOFF_SIZE;
                uint16_t kRel = ApfsRd16(NodeBuf + entryOff);
                uint32_t kOff = keyStart + (uint32_t)kRel;
                uint64_t okOid, okXid;
                if (kOff + 16u > valEnd)
                    continue;
                okOid = ApfsRd64(NodeBuf + kOff);
                okXid = ApfsRd64(NodeBuf + kOff + 8u);
                if (okOid < TargetOid || (okOid == TargetOid && okXid <= MaxXid))
                    chosen = (int)i;
            }
            if (chosen < 0)
                continue;
            /* Push candidate child and any earlier child with ok_oid == TargetOid. */
            for (int i = chosen; i >= 0 && sp < (int)APFS_MAX_BTREE_DEPTH; --i) {
                uint32_t entryOff = (uint32_t)BT_NODE_HDR_SIZE + (uint32_t)tocOff + (uint32_t)i * BT_KVOFF_SIZE;
                uint16_t kRel = ApfsRd16(NodeBuf + entryOff);
                uint16_t vRel = ApfsRd16(NodeBuf + entryOff + 2u);
                uint32_t kOff = keyStart + (uint32_t)kRel;
                uint32_t vOff;
                uint64_t okOid, childPaddr;

                if (kOff + 16u > valEnd || (uint32_t)vRel < 8u || (uint32_t)vRel > valEnd)
                    continue;
                okOid = ApfsRd64(NodeBuf + kOff);
                if (i < chosen && okOid != TargetOid) {
                    /* Still include the immediate predecessor of the first ok_oid == TargetOid key
                     * because an older xid for TargetOid could sit at its right edge. */
                    if (i + 1 < (int)nkeys) {
                        uint32_t nextOff = (uint32_t)BT_NODE_HDR_SIZE + (uint32_t)tocOff +
                                           (uint32_t)(i + 1) * BT_KVOFF_SIZE;
                        uint16_t nkRel = ApfsRd16(NodeBuf + nextOff);
                        uint32_t nkOff = keyStart + (uint32_t)nkRel;
                        if (nkOff + 8u <= valEnd && ApfsRd64(NodeBuf + nkOff) == TargetOid) {
                            /* Include this boundary child too, then stop. */
                            vOff = valEnd - (uint32_t)vRel;
                            childPaddr = ApfsRd64(NodeBuf + vOff);
                            stackPaddr[sp++] = childPaddr;
                        }
                    }
                    break;
                }
                vOff = valEnd - (uint32_t)vRel;
                childPaddr = ApfsRd64(NodeBuf + vOff);
                stackPaddr[sp++] = childPaddr;
            }
        }
    }

    return found;
}

static void
ApfsAddOrUpdateCandidate(
    APPLE_APFS_BOOT_CANDIDATE *Out,
    uint32_t MaxOut,
    uint32_t *Count,
    uint32_t GptPartNum,
    uint64_t PartOffset,
    uint64_t PartSize,
    const uint8_t PartUuidRaw[16],
    const uint8_t VgUuid[16],
    const char *VolName,
    uint16_t Role
    )
{
    uint32_t idx;
    for (idx = 0u; idx < *Count; ++idx) {
        if (ApfsMemEq(Out[idx].PartUuidRaw, PartUuidRaw, 16u) &&
            ApfsMemEq(Out[idx].VgUuid, VgUuid, 16u)) {
            Out[idx].VolumeCount++;
            if (Role == APFS_VOL_ROLE_SYSTEM || Out[idx].BestRole != APFS_VOL_ROLE_SYSTEM) {
                if (Role == APFS_VOL_ROLE_SYSTEM || Out[idx].Name[0] == '\0') {
                    size_t n = 0u;
                    while (n + 1u < APPLE_APFS_MAX_NAME_LEN && VolName[n] != '\0') {
                        Out[idx].Name[n] = VolName[n];
                        n++;
                    }
                    Out[idx].Name[n] = '\0';
                    Out[idx].BestRole = Role;
                }
            }
            return;
        }
    }

    if (*Count >= MaxOut)
        return;

    APPLE_APFS_BOOT_CANDIDATE *c = &Out[(*Count)++];
    ApfsZero(c, sizeof(*c));
    c->GptPartNumber = GptPartNum;
    c->PartByteOffset = PartOffset;
    c->PartByteSize = PartSize;
    ApfsCopy(c->PartUuidRaw, PartUuidRaw, 16u);
    ApfsCopy(c->VgUuid, VgUuid, 16u);
    c->BestRole = Role;
    c->VolumeCount = 1u;
    {
        size_t n = 0u;
        while (n + 1u < APPLE_APFS_MAX_NAME_LEN && VolName[n] != '\0') {
            c->Name[n] = VolName[n];
            n++;
        }
        c->Name[n] = '\0';
    }
    ApfsFormatUuidUpper(PartUuidRaw, c->PartUuidStr);
    ApfsFormatUuidUpper(VgUuid, c->VgUuidStr);
    ApfsBuildBootString(c);
}

static void
ApfsScanContainer(
    APPLE_APFS_READ_BLOCK ReadFn,
    void *Context,
    uint32_t GptPartNum,
    uint64_t PartOffset,
    uint64_t PartSize,
    const uint8_t PartUuidRaw[16],
    APPLE_APFS_BOOT_CANDIDATE *Out,
    uint32_t MaxOut,
    uint32_t *Count,
    uint8_t *ScratchA,
    uint8_t *ScratchB
    )
{
    uint32_t blockSize;
    uint64_t bestXid;
    uint32_t xpDescBlocks;
    uint64_t xpDescBase;
    uint64_t omapOid;
    uint64_t treeOid;
    uint64_t fsOids[APFS_MAX_FS_OIDS];

    if (PartSize < 4096u)
        return;

    if (!ReadFn(Context, PartOffset, ScratchA, 4096u))
        return;
    if (ApfsRd32(ScratchA + 32u) != APFS_NX_MAGIC)
        return;

    blockSize = ApfsRd32(ScratchA + 36u);
    if (!ApfsValidBlockSize(blockSize) || PartSize < (uint64_t)blockSize)
        return;

    /* Copy initial NXSB into ScratchA at full blockSize (if > 4096). */
    if (blockSize > 4096u && !ApfsReadBlockChecked(ReadFn, Context, PartOffset, PartSize,
                                                   0ULL, blockSize, ScratchA)) {
        return;
    }

    bestXid = ApfsRd64(ScratchA + 16u);
    xpDescBlocks = ApfsRd32(ScratchA + 104u);
    xpDescBase = ApfsRd64(ScratchA + 112u);

    if ((xpDescBlocks & 0x80000000u) == 0u) {
        uint32_t nScan = xpDescBlocks;
        if (nScan > APFS_MAX_XP_SCAN)
            nScan = APFS_MAX_XP_SCAN;
        for (uint32_t i = 0u; i < nScan; ++i) {
            if (!ApfsReadBlockChecked(ReadFn, Context, PartOffset, PartSize,
                                      xpDescBase + (uint64_t)i, blockSize, ScratchB)) {
                break;
            }
            if (ApfsRd32(ScratchB + 32u) == APFS_NX_MAGIC) {
                uint64_t xid = ApfsRd64(ScratchB + 16u);
                if (xid > bestXid && ApfsRd32(ScratchB + 36u) == blockSize) {
                    bestXid = xid;
                    ApfsCopy(ScratchA, ScratchB, blockSize);
                }
            }
        }
    }

    omapOid = ApfsRd64(ScratchA + 160u);
    for (uint32_t i = 0u; i < APFS_MAX_FS_OIDS; ++i)
        fsOids[i] = ApfsRd64(ScratchA + 184u + (size_t)i * 8u);

    if (!ApfsReadBlockChecked(ReadFn, Context, PartOffset, PartSize,
                              omapOid, blockSize, ScratchA)) {
        return;
    }
    treeOid = ApfsRd64(ScratchA + 48u);
    if (treeOid == 0ULL)
        return;

    for (uint32_t i = 0u; i < APFS_MAX_FS_OIDS; ++i) {
        uint64_t vsbPaddr = 0ULL;
        const uint8_t *vgUuid;
        uint16_t role;
        char volName[APPLE_APFS_MAX_NAME_LEN];

        if (fsOids[i] == 0ULL)
            continue;
        if (!ApfsOmapLookup(ReadFn, Context, PartOffset, PartSize, blockSize,
                            treeOid, fsOids[i], bestXid, &vsbPaddr, ScratchB)) {
            continue;
        }
        if (!ApfsReadBlockChecked(ReadFn, Context, PartOffset, PartSize,
                                  vsbPaddr, blockSize, ScratchA)) {
            continue;
        }
        if (ApfsRd32(ScratchA + 32u) != APFS_VSB_MAGIC)
            continue;
        vgUuid = ScratchA + 1008u;
        if (ApfsIsNil16(vgUuid))
            continue;
        role = ApfsRd16(ScratchA + 964u);
        for (size_t c = 0u; c + 1u < APPLE_APFS_MAX_NAME_LEN; ++c) {
            uint8_t ch = ScratchA[704u + c];
            volName[c] = (char)ch;
            if (ch == 0u)
                break;
        }
        volName[APPLE_APFS_MAX_NAME_LEN - 1u] = '\0';

        ApfsAddOrUpdateCandidate(Out, MaxOut, Count, GptPartNum, PartOffset, PartSize,
                                 PartUuidRaw, vgUuid, volName, role);
    }
}

int
AppleNvramApfsScan(
    APPLE_APFS_READ_BLOCK ReadFn,
    void *Context,
    uint32_t SectorSize,
    APPLE_APFS_SCRATCH *Scratch,
    APPLE_APFS_BOOT_CANDIDATE *Out,
    uint32_t MaxOut
    )
{
    uint64_t entryLba;
    uint32_t numEntries;
    uint32_t entrySize;
    uint32_t partBufBytes;
    uint32_t count = 0u;

    if (!ReadFn || !Scratch || !Out || MaxOut == 0u ||
        (SectorSize != 512u && SectorSize != 4096u)) {
        return -1;
    }

    if (!ReadFn(Context, (uint64_t)SectorSize, Scratch->GptBuf, SectorSize))
        return -1;
    if (!ApfsMemEq(Scratch->GptBuf, (const uint8_t *)"EFI PART", 8u))
        return -1;

    entryLba = ApfsRd64(Scratch->GptBuf + 72u);
    numEntries = ApfsRd32(Scratch->GptBuf + 80u);
    entrySize = ApfsRd32(Scratch->GptBuf + 84u);

    if (entrySize < 128u || entrySize > 512u || numEntries == 0u)
        return -1;
    if (numEntries > 256u)
        numEntries = 256u;

    partBufBytes = ((numEntries * entrySize) + SectorSize - 1u) & ~(SectorSize - 1u);
    if (partBufBytes > sizeof(Scratch->PartBuf)) {
        partBufBytes = (uint32_t)sizeof(Scratch->PartBuf);
        numEntries = partBufBytes / entrySize;
    }

    if (!ReadFn(Context, entryLba * (uint64_t)SectorSize, Scratch->PartBuf, partBufBytes))
        return -1;

    for (uint32_t i = 0u; i < numEntries; ++i) {
        const uint8_t *e = Scratch->PartBuf + (size_t)i * entrySize;
        uint64_t firstLba, lastLba, partOffset, partSize;

        if (!ApfsMemEq(e, kGptApfsTypeGuid, 16u))
            continue;
        firstLba = ApfsRd64(e + 32u);
        lastLba = ApfsRd64(e + 40u);
        if (firstLba == 0ULL || lastLba < firstLba)
            continue;
        if (firstLba > UINT64_MAX / (uint64_t)SectorSize)
            continue;
        partOffset = firstLba * (uint64_t)SectorSize;
        if ((lastLba - firstLba + 1ULL) > UINT64_MAX / (uint64_t)SectorSize)
            continue;
        partSize = (lastLba - firstLba + 1ULL) * (uint64_t)SectorSize;

        ApfsScanContainer(ReadFn, Context, i + 1u, partOffset, partSize,
                          e + 16u, Out, MaxOut, &count, Scratch->ScratchA, Scratch->ScratchB);
    }

    return (int)count;
}
