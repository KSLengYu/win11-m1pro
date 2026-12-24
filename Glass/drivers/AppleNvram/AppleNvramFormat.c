/* SPDX-License-Identifier: MIT */
/*
 * AppleNvramFormat.c - Portable zero-allocation Apple NVRAM v3 and v1/v2 parser.
 */

#include "AppleNvramFormat.h"

#define V3_STORE_HEADER_SIZE       24u
#define V3_VAR_HEADER_SIZE         36u
#define V3_STORE_VERSION           0x01u
#define V3_VAR_DATA_MAGIC          0x55aau
#define V3_VAR_ADDED               0x7fu

static const uint8_t kV3CommonGuid[16] = {
    0x7cu, 0x43u, 0x61u, 0x10u, 0xabu, 0x2au, 0x4bu, 0xbbu,
    0xa8u, 0x80u, 0xfeu, 0x41u, 0x99u, 0x5cu, 0x9fu, 0x82u
};

static const uint8_t kV3SystemGuid[16] = {
    0x40u, 0xa0u, 0xddu, 0xd2u, 0x77u, 0xf8u, 0x43u, 0x92u,
    0xb4u, 0xa3u, 0x1eu, 0x73u, 0x04u, 0x20u, 0x65u, 0x16u
};

static void
NvFmtZero(void *Ptr, size_t Len)
{
    uint8_t *b = (uint8_t *)Ptr;
    for (size_t i = 0; i < Len; ++i)
        b[i] = 0u;
}

static int
NvFmtMemEq(const uint8_t *A, const uint8_t *B, size_t Len)
{
    for (size_t i = 0; i < Len; ++i) {
        if (A[i] != B[i])
            return 0;
    }
    return 1;
}

static uint16_t
NvFmtRd16(const uint8_t *P)
{
    return (uint16_t)((uint16_t)P[0] | ((uint16_t)P[1] << 8));
}

static uint32_t
NvFmtRd32(const uint8_t *P)
{
    return (uint32_t)P[0] |
           ((uint32_t)P[1] << 8) |
           ((uint32_t)P[2] << 16) |
           ((uint32_t)P[3] << 24);
}

static void
NvFmtWr16(uint8_t *P, uint16_t V)
{
    P[0] = (uint8_t)(V & 0xffu);
    P[1] = (uint8_t)((V >> 8) & 0xffu);
}

static void
NvFmtWr32(uint8_t *P, uint32_t V)
{
    P[0] = (uint8_t)(V & 0xffu);
    P[1] = (uint8_t)((V >> 8) & 0xffu);
    P[2] = (uint8_t)((V >> 16) & 0xffu);
    P[3] = (uint8_t)((V >> 24) & 0xffu);
}

static void
NvFmtCopy(uint8_t *Dst, const uint8_t *Src, size_t Len)
{
    for (size_t i = 0u; i < Len; ++i)
        Dst[i] = Src[i];
}

static void
NvFmtFill(uint8_t *Dst, uint8_t Val, size_t Len)
{
    for (size_t i = 0u; i < Len; ++i)
        Dst[i] = Val;
}

static size_t
NvFmtStrLen(const char *S)
{
    size_t n = 0u;
    while (S && S[n] != '\0')
        n++;
    return n;
}

uint32_t
AppleNvramCrc32(const uint8_t *Data, size_t Len)
{
    uint32_t crc = 0xffffffffu;
    for (size_t i = 0; i < Len; ++i) {
        crc ^= (uint32_t)Data[i];
        for (unsigned b = 0u; b < 8u; ++b) {
            if ((crc & 1u) != 0u)
                crc = (crc >> 1) ^ 0xedb88320u;
            else
                crc >>= 1;
        }
    }
    return ~crc;
}

uint32_t
AppleNvramAdler32(const uint8_t *Data, size_t Len)
{
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0; i < Len; ++i) {
        s1 = (s1 + (uint32_t)Data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16) | s1;
}

static uint8_t
ChrpAdd(uint8_t Lhs, uint8_t Rhs)
{
    uint16_t sum = (uint16_t)Lhs + (uint16_t)Rhs;
    return (uint8_t)((sum & 0xffu) + (sum >> 8));
}

static int
ChrpParseHeader(const uint8_t *H, uint8_t *SigOut, uint16_t *BlocksOut,
                const uint8_t **NameOut, uint32_t *NameLenOut)
{
    uint8_t sig = H[0];
    uint8_t stored = H[1];
    uint16_t blocks = NvFmtRd16(H + 2);
    uint32_t nameLen = 12u;
    uint8_t calc = 0u;

    while (nameLen > 0u && H[4u + nameLen - 1u] == 0u)
        nameLen--;

    for (uint32_t i = 0u; i < nameLen; ++i)
        calc = ChrpAdd(calc, H[4u + i]);
    calc = ChrpAdd(calc, sig);
    calc = ChrpAdd(calc, (uint8_t)(blocks & 0xffu));
    calc = ChrpAdd(calc, (uint8_t)(blocks >> 8));

    if (calc != stored)
        return 0;

    if (SigOut) *SigOut = sig;
    if (BlocksOut) *BlocksOut = blocks;
    if (NameOut) *NameOut = H + 4u;
    if (NameLenOut) *NameLenOut = nameLen;
    return 1;
}

static int
ChrpNameEq(const uint8_t *Name, uint32_t NameLen, const char *Lit)
{
    size_t litLen = NvFmtStrLen(Lit);
    if (NameLen != litLen)
        return 0;
    return NvFmtMemEq(Name, (const uint8_t *)Lit, litLen);
}

static int
V1V2Unescape(const uint8_t *Src, size_t SrcLen, uint8_t *Dst, size_t DstCap, uint32_t *OutLen)
{
    size_t out = 0u;
    for (size_t i = 0u; i < SrcLen; ++i) {
        uint8_t b = Src[i];
        if (b != 0xffu) {
            if (Dst) {
                if (out >= DstCap)
                    return 0;
                Dst[out] = b;
            }
            out++;
        } else {
            if (i + 1u >= SrcLen)
                return 0;
            uint8_t countByte = Src[++i];
            uint8_t fill = ((countByte & 0x80u) != 0u) ? 0xffu : 0x00u;
            uint32_t rep = (uint32_t)(countByte & 0x7fu);
            if (rep == 0u)
                return 0;
            for (uint32_t r = 0u; r < rep; ++r) {
                if (Dst) {
                    if (out >= DstCap)
                        return 0;
                    Dst[out] = fill;
                }
                out++;
            }
        }
    }
    if (OutLen)
        *OutLen = (uint32_t)out;
    return 1;
}

static int
V3ParseBank(const uint8_t *Bank, size_t BankLen, uint32_t Offset, APPLE_NVRAM_BANK_INFO *Info)
{
    int allFf = 1;
    uint32_t storeSize;
    uint32_t pos;

    NvFmtZero(Info, sizeof(*Info));
    Info->Offset = Offset;

    if (BankLen < V3_STORE_HEADER_SIZE) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    for (size_t i = 0u; i < BankLen; ++i) {
        if (Bank[i] != 0xffu) {
            allFf = 0;
            break;
        }
    }
    if (allFf) {
        Info->Status = AppleNvramBankEmpty;
        return 0;
    }

    if (Bank[0] != '3' || Bank[1] != 'V' || Bank[2] != 'V' || Bank[3] != 'N') {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }
    storeSize = NvFmtRd32(Bank + 4);
    Info->Generation = NvFmtRd32(Bank + 8);
    Info->State = Bank[12];
    Info->Flags = Bank[13];
    Info->Version = Bank[14];
    Info->SystemLimit = NvFmtRd32(Bank + 16);
    Info->CommonLimit = NvFmtRd32(Bank + 20);
    Info->StoreSize = storeSize;

    if (Info->Version != V3_STORE_VERSION || storeSize < V3_STORE_HEADER_SIZE || storeSize > BankLen) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    pos = V3_STORE_HEADER_SIZE;
    while (pos + V3_VAR_HEADER_SIZE <= storeSize) {
        int empty = 1;
        uint16_t startId;
        uint8_t state;
        uint32_t nameSize;
        uint32_t dataSize;
        const uint8_t *guid;
        uint32_t storedCrc;
        uint32_t calcCrc;
        uint32_t totalSize;

        for (uint32_t i = 0u; i < V3_VAR_HEADER_SIZE; ++i) {
            if (Bank[pos + i] != 0x00u && Bank[pos + i] != 0xffu) {
                empty = 0;
                break;
            }
        }
        if (empty)
            break;

        startId = NvFmtRd16(Bank + pos);
        if (startId != V3_VAR_DATA_MAGIC)
            break;

        state = Bank[pos + 2];
        nameSize = NvFmtRd32(Bank + pos + 8);
        dataSize = NvFmtRd32(Bank + pos + 12);
        guid = Bank + pos + 16;
        storedCrc = NvFmtRd32(Bank + pos + 32);

        if (nameSize == 0u || nameSize > storeSize || dataSize > storeSize)
            break;
        if (V3_VAR_HEADER_SIZE > storeSize - pos)
            break;
        if (nameSize > storeSize - pos - V3_VAR_HEADER_SIZE)
            break;
        if (dataSize > storeSize - pos - V3_VAR_HEADER_SIZE - nameSize)
            break;

        totalSize = V3_VAR_HEADER_SIZE + nameSize + dataSize;
        calcCrc = AppleNvramCrc32(Bank + pos + V3_VAR_HEADER_SIZE + nameSize, dataSize);
        if (calcCrc != storedCrc) {
            Info->Status = AppleNvramBankInvalid;
            return 0;
        }

        Info->TotalVarCount++;
        if (state == V3_VAR_ADDED) {
            Info->ActiveVarCount++;
            if (NvFmtMemEq(guid, kV3SystemGuid, 16u))
                Info->SystemUsed += totalSize;
            else if (NvFmtMemEq(guid, kV3CommonGuid, 16u))
                Info->CommonUsed += totalSize;
        }
        pos += totalSize;
    }

    Info->Status = AppleNvramBankValid;
    return 1;
}

static int
V1V2ParseSectionCount(const uint8_t *Sec, size_t SecBytes, uint32_t *ActiveOut)
{
    size_t pos = 16u;
    uint32_t count = 0u;
    while (pos < SecBytes) {
        size_t zero = pos;
        size_t eq;
        while (zero < SecBytes && Sec[zero] != 0u)
            zero++;
        if (zero >= SecBytes)
            break;
        eq = pos;
        while (eq < zero && Sec[eq] != (uint8_t)'=')
            eq++;
        if (eq >= zero)
            break;
        count++;
        pos = zero + 1u;
    }
    if (ActiveOut)
        *ActiveOut = count;
    return 1;
}

static int
V1V2ParseBank(const uint8_t *Bank, size_t BankLen, uint32_t Offset, APPLE_NVRAM_BANK_INFO *Info)
{
    uint16_t hdrBlocks = 0u, s1Blocks = 0u, s2Blocks = 0u;
    const uint8_t *name = NULL, *s1Name = NULL, *s2Name = NULL;
    uint32_t nameLen = 0u, s1NameLen = 0u, s2NameLen = 0u;
    uint32_t storedAdler, calcAdler, gen;
    size_t s1Off, s1Bytes, s2Off, s2Bytes, totalBytes;
    const uint8_t *comSec = NULL, *sysSec = NULL;
    size_t comBytes = 0u, sysBytes = 0u;
    uint32_t comCount = 0u, sysCount = 0u;
    int allFf = 1;

    NvFmtZero(Info, sizeof(*Info));
    Info->Offset = Offset;

    if (BankLen < 64u) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }
    for (size_t i = 0u; i < BankLen; ++i) {
        if (Bank[i] != 0xffu) {
            allFf = 0;
            break;
        }
    }
    if (allFf) {
        Info->Status = AppleNvramBankEmpty;
        return 0;
    }

    if (!ChrpParseHeader(Bank, NULL, &hdrBlocks, &name, &nameLen) ||
        !ChrpNameEq(name, nameLen, "nvram")) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    storedAdler = NvFmtRd32(Bank + 16);
    gen = NvFmtRd32(Bank + 20);

    s1Off = 32u;
    if (s1Off + 16u > BankLen) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }
    if (!ChrpParseHeader(Bank + s1Off, NULL, &s1Blocks, &s1Name, &s1NameLen)) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }
    s1Bytes = (size_t)s1Blocks * 16u;
    if (s1Bytes < 16u || s1Bytes > BankLen - s1Off) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    s2Off = s1Off + s1Bytes;
    if (s2Off + 16u > BankLen) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }
    if (!ChrpParseHeader(Bank + s2Off, NULL, &s2Blocks, &s2Name, &s2NameLen)) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }
    s2Bytes = (size_t)s2Blocks * 16u;
    if (s2Bytes < 16u || s2Bytes > BankLen - s2Off) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    totalBytes = s2Off + s2Bytes;
    calcAdler = AppleNvramAdler32(Bank + 20u, totalBytes - 20u);
    if (calcAdler != storedAdler) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    if (ChrpNameEq(s1Name, s1NameLen, "common")) {
        comSec = Bank + s1Off;
        comBytes = s1Bytes;
    } else if (ChrpNameEq(s1Name, s1NameLen, "system")) {
        sysSec = Bank + s1Off;
        sysBytes = s1Bytes;
    }
    if (ChrpNameEq(s2Name, s2NameLen, "common")) {
        comSec = Bank + s2Off;
        comBytes = s2Bytes;
    } else if (ChrpNameEq(s2Name, s2NameLen, "system")) {
        sysSec = Bank + s2Off;
        sysBytes = s2Bytes;
    }
    if (!comSec || !sysSec) {
        Info->Status = AppleNvramBankInvalid;
        return 0;
    }

    V1V2ParseSectionCount(comSec, comBytes, &comCount);
    V1V2ParseSectionCount(sysSec, sysBytes, &sysCount);

    Info->Status = AppleNvramBankValid;
    Info->StoreSize = (uint32_t)totalBytes;
    Info->Generation = gen;
    Info->TotalVarCount = comCount + sysCount;
    Info->ActiveVarCount = comCount + sysCount;
    Info->CommonLimit = (uint32_t)comBytes;
    Info->SystemLimit = (uint32_t)sysBytes;
    return 1;
}

static int
TryParseV3(const uint8_t *Buf, size_t Len, APPLE_NVRAM_PARSED *Out)
{
    uint32_t count = (uint32_t)(Len / APPLE_NVRAM_BANK_SIZE);
    int foundAny = 0;

    if (count == 0u)
        return 0;
    if (count > APPLE_NVRAM_MAX_BANKS)
        count = APPLE_NVRAM_MAX_BANKS;

    NvFmtZero(Out, sizeof(*Out));
    Out->Format = AppleNvramFormatV3;
    Out->BankSize = APPLE_NVRAM_BANK_SIZE;
    Out->BankCount = count;

    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t off = i * APPLE_NVRAM_BANK_SIZE;
        APPLE_NVRAM_BANK_INFO *b = &Out->Banks[i];
        int ok = V3ParseBank(Buf + off, APPLE_NVRAM_BANK_SIZE, off, b);
        if (ok) {
            Out->ValidBanks++;
            if (!foundAny || b->Generation > Out->ActiveGeneration) {
                Out->ActiveBankIndex = i;
                Out->ActiveGeneration = b->Generation;
                foundAny = 1;
            }
        } else if (b->Status == AppleNvramBankEmpty) {
            Out->EmptyBanks++;
        } else {
            Out->InvalidBanks++;
        }
    }
    return foundAny;
}

static int
TryParseV1V2(const uint8_t *Buf, size_t Len, APPLE_NVRAM_PARSED *Out)
{
    uint32_t count = (Len >= 2u * APPLE_NVRAM_BANK_SIZE) ? 2u : (uint32_t)(Len / APPLE_NVRAM_BANK_SIZE);
    int foundAny = 0;

    if (count == 0u)
        return 0;

    NvFmtZero(Out, sizeof(*Out));
    Out->Format = AppleNvramFormatV1V2;
    Out->BankSize = APPLE_NVRAM_BANK_SIZE;
    Out->BankCount = count;

    for (uint32_t i = 0u; i < count; ++i) {
        uint32_t off = i * APPLE_NVRAM_BANK_SIZE;
        APPLE_NVRAM_BANK_INFO *b = &Out->Banks[i];
        int ok = V1V2ParseBank(Buf + off, APPLE_NVRAM_BANK_SIZE, off, b);
        if (ok) {
            Out->ValidBanks++;
            if (!foundAny || b->Generation > Out->ActiveGeneration) {
                Out->ActiveBankIndex = i;
                Out->ActiveGeneration = b->Generation;
                foundAny = 1;
            }
        } else if (b->Status == AppleNvramBankEmpty) {
            Out->EmptyBanks++;
        } else {
            Out->InvalidBanks++;
        }
    }
    return foundAny;
}

int
AppleNvramParse(const uint8_t *Buf, size_t Len, APPLE_NVRAM_PARSED *Out)
{
    if (!Buf || Len < APPLE_NVRAM_BANK_SIZE || !Out)
        return 0;

    if (TryParseV3(Buf, Len, Out))
        return 1;
    if (TryParseV1V2(Buf, Len, Out))
        return 1;

    NvFmtZero(Out, sizeof(*Out));
    return 0;
}

static int
EnumV3(const uint8_t *Bank, uint32_t StoreSize, APPLE_NVRAM_VAR_CALLBACK Cb, void *UserCtx)
{
    uint32_t pos = V3_STORE_HEADER_SIZE;
    while (pos + V3_VAR_HEADER_SIZE <= StoreSize) {
        int empty = 1;
        uint16_t startId;
        uint8_t state;
        uint32_t nameSize;
        uint32_t dataSize;
        const uint8_t *guid;
        uint32_t keyLen;
        int isSys;

        for (uint32_t i = 0u; i < V3_VAR_HEADER_SIZE; ++i) {
            if (Bank[pos + i] != 0x00u && Bank[pos + i] != 0xffu) {
                empty = 0;
                break;
            }
        }
        if (empty)
            break;

        startId = NvFmtRd16(Bank + pos);
        if (startId != V3_VAR_DATA_MAGIC)
            break;

        state = Bank[pos + 2];
        nameSize = NvFmtRd32(Bank + pos + 8);
        dataSize = NvFmtRd32(Bank + pos + 12);
        guid = Bank + pos + 16;

        if (nameSize == 0u ||
            V3_VAR_HEADER_SIZE > StoreSize - pos ||
            nameSize > StoreSize - pos - V3_VAR_HEADER_SIZE ||
            dataSize > StoreSize - pos - V3_VAR_HEADER_SIZE - nameSize) {
            break;
        }

        if (state == V3_VAR_ADDED) {
            const uint8_t *key = Bank + pos + V3_VAR_HEADER_SIZE;
            const uint8_t *val = key + nameSize;
            keyLen = nameSize;
            if (keyLen > 0u && key[keyLen - 1u] == 0u)
                keyLen--;
            isSys = NvFmtMemEq(guid, kV3SystemGuid, 16u) ? 1 : 0;
            if (!Cb(isSys, key, keyLen, val, dataSize, UserCtx))
                return 0;
        }

        pos += V3_VAR_HEADER_SIZE + nameSize + dataSize;
    }
    return 1;
}

static int
EnumV1V2Section(const uint8_t *Sec, size_t SecBytes, int IsSystem,
                APPLE_NVRAM_VAR_CALLBACK Cb, void *UserCtx)
{
    uint8_t decodeBuf[1024];
    size_t pos = 16u;

    while (pos < SecBytes) {
        size_t zero = pos;
        size_t eq;
        uint32_t decLen = 0u;
        while (zero < SecBytes && Sec[zero] != 0u)
            zero++;
        if (zero >= SecBytes)
            break;
        eq = pos;
        while (eq < zero && Sec[eq] != (uint8_t)'=')
            eq++;
        if (eq >= zero)
            break;
        if (V1V2Unescape(Sec + eq + 1u, zero - (eq + 1u),
                         decodeBuf, sizeof(decodeBuf), &decLen)) {
            if (!Cb(IsSystem, Sec + pos, (uint32_t)(eq - pos), decodeBuf, decLen, UserCtx))
                return 0;
        }
        pos = zero + 1u;
    }
    return 1;
}

static int
EnumV1V2(const uint8_t *Bank, size_t BankLen, APPLE_NVRAM_VAR_CALLBACK Cb, void *UserCtx)
{
    uint16_t s1Blocks = 0u, s2Blocks = 0u;
    const uint8_t *s1Name = NULL, *s2Name = NULL;
    uint32_t s1NameLen = 0u, s2NameLen = 0u;
    size_t s1Off = 32u, s1Bytes, s2Off, s2Bytes;

    if (BankLen < 64u)
        return 0;
    if (!ChrpParseHeader(Bank + s1Off, NULL, &s1Blocks, &s1Name, &s1NameLen))
        return 0;
    s1Bytes = (size_t)s1Blocks * 16u;
    if (s1Bytes < 16u || s1Bytes > BankLen - s1Off)
        return 0;

    s2Off = s1Off + s1Bytes;
    if (s2Off + 16u > BankLen)
        return 0;
    if (!ChrpParseHeader(Bank + s2Off, NULL, &s2Blocks, &s2Name, &s2NameLen))
        return 0;
    s2Bytes = (size_t)s2Blocks * 16u;
    if (s2Bytes < 16u || s2Bytes > BankLen - s2Off)
        return 0;

    if (!EnumV1V2Section(Bank + s1Off, s1Bytes,
                         ChrpNameEq(s1Name, s1NameLen, "system") ? 1 : 0, Cb, UserCtx))
        return 0;
    return EnumV1V2Section(Bank + s2Off, s2Bytes,
                           ChrpNameEq(s2Name, s2NameLen, "system") ? 1 : 0, Cb, UserCtx);
}

int
AppleNvramEnumVars(
    const uint8_t *Buf,
    size_t Len,
    const APPLE_NVRAM_PARSED *Parsed,
    APPLE_NVRAM_VAR_CALLBACK Cb,
    void *UserCtx
    )
{
    const APPLE_NVRAM_BANK_INFO *b;
    if (!Buf || !Parsed || !Cb || Parsed->ValidBanks == 0u ||
        Parsed->ActiveBankIndex >= Parsed->BankCount) {
        return 0;
    }
    b = &Parsed->Banks[Parsed->ActiveBankIndex];
    if (b->Status != AppleNvramBankValid ||
        (size_t)b->Offset >= Len ||
        (size_t)b->StoreSize > Len - (size_t)b->Offset) {
        return 0;
    }

    if (Parsed->Format == AppleNvramFormatV3)
        return EnumV3(Buf + b->Offset, b->StoreSize, Cb, UserCtx);
    if (Parsed->Format == AppleNvramFormatV1V2)
        return EnumV1V2(Buf + b->Offset, b->StoreSize, Cb, UserCtx);
    return 0;
}

typedef struct _FIND_VAR_CTX {
    int WantSystem;
    const char *Key;
    size_t KeyLen;
    int Found;
    const uint8_t *ValOut;
    uint32_t ValLenOut;
    uint8_t *CopyBuf;
    size_t CopyCap;
} FIND_VAR_CTX;

static int
FindVarCallback(
    int IsSystem,
    const uint8_t *Key,
    uint32_t KeyLen,
    const uint8_t *Val,
    uint32_t ValLen,
    void *UserCtx
    )
{
    FIND_VAR_CTX *c = (FIND_VAR_CTX *)UserCtx;
    if (IsSystem != c->WantSystem || (size_t)KeyLen != c->KeyLen)
        return 1;
    if (!NvFmtMemEq(Key, (const uint8_t *)c->Key, c->KeyLen))
        return 1;

    if (c->CopyBuf != NULL) {
        if (ValLen > c->CopyCap) {
            c->Found = 0;
            return 0;
        }
        for (uint32_t i = 0u; i < ValLen; ++i)
            c->CopyBuf[i] = Val[i];
        c->ValOut = c->CopyBuf;
    } else {
        c->ValOut = Val;
    }
    c->ValLenOut = ValLen;
    c->Found = 1;
    return 0;
}

int
AppleNvramFindVar(
    const uint8_t *Buf,
    size_t Len,
    const APPLE_NVRAM_PARSED *Parsed,
    int IsSystem,
    const char *Key,
    const uint8_t **ValOut,
    uint32_t *ValLenOut,
    uint8_t *UnescapeBuf,
    size_t UnescapeCap
    )
{
    FIND_VAR_CTX ctx;
    if (!Buf || !Parsed || !Key || !ValOut || !ValLenOut)
        return 0;

    NvFmtZero(&ctx, sizeof(ctx));
    ctx.WantSystem = IsSystem ? 1 : 0;
    ctx.Key = Key;
    ctx.KeyLen = NvFmtStrLen(Key);
    ctx.CopyBuf = UnescapeBuf;
    ctx.CopyCap = UnescapeCap;

    (void)AppleNvramEnumVars(Buf, Len, Parsed, FindVarCallback, &ctx);
    if (!ctx.Found)
        return 0;

    *ValOut = ctx.ValOut;
    *ValLenOut = ctx.ValLenOut;
    return 1;
}

static int
V1V2Escape(const uint8_t *Src, size_t SrcLen, uint8_t *Dst, size_t DstCap, size_t *OutLen)
{
    size_t out = 0u;
    size_t i = 0u;
    while (i < SrcLen) {
        uint8_t b = Src[i];
        if (b == 0x00u || b == 0xffu) {
            size_t run = 1u;
            while (i + run < SrcLen && Src[i + run] == b && run < 127u)
                run++;
            if (out + 2u > DstCap)
                return 0;
            Dst[out++] = 0xffu;
            Dst[out++] = (uint8_t)((b == 0xffu ? 0x80u : 0x00u) | (uint8_t)run);
            i += run;
        } else {
            if (out + 1u > DstCap)
                return 0;
            Dst[out++] = b;
            i++;
        }
    }
    *OutLen = out;
    return 1;
}

static int
KeyEqLit(const uint8_t *Key, uint32_t KeyLen, const char *Lit)
{
    size_t litLen = NvFmtStrLen(Lit);
    if ((size_t)KeyLen != litLen)
        return 0;
    return NvFmtMemEq(Key, (const uint8_t *)Lit, litLen);
}

int
AppleNvramValidateSingleBank(
    uint32_t ExpectedFormat,
    const uint8_t *Bank64K,
    size_t BankLen,
    uint32_t ExpectedGen,
    int RequireBootVolume
    )
{
    APPLE_NVRAM_BANK_INFO info;

    if (!Bank64K || BankLen != APPLE_NVRAM_BANK_SIZE)
        return 0;

    if (ExpectedFormat == AppleNvramFormatV3) {
        uint32_t pos;
        if (!V3ParseBank(Bank64K, BankLen, 0u, &info))
            return 0;
        if (info.Status != AppleNvramBankValid ||
            info.Generation != ExpectedGen ||
            info.StoreSize < V3_STORE_HEADER_SIZE ||
            info.StoreSize > APPLE_NVRAM_BANK_SIZE) {
            return 0;
        }
        if (info.SystemLimit != 0u && info.SystemUsed > info.SystemLimit)
            return 0;
        if (info.CommonLimit != 0u && info.CommonUsed > info.CommonLimit)
            return 0;

        /* Ensure clean termination and no trailing garbage inside StoreSize. */
        pos = V3_STORE_HEADER_SIZE;
        while (pos + V3_VAR_HEADER_SIZE <= info.StoreSize) {
            int empty = 1;
            uint16_t startId;
            uint32_t nameSize;
            uint32_t dataSize;
            uint32_t totalSize;

            for (uint32_t i = 0u; i < V3_VAR_HEADER_SIZE; ++i) {
                if (Bank64K[pos + i] != 0x00u && Bank64K[pos + i] != 0xffu) {
                    empty = 0;
                    break;
                }
            }
            if (empty)
                break;

            startId = NvFmtRd16(Bank64K + pos);
            if (startId != V3_VAR_DATA_MAGIC)
                return 0;

            nameSize = NvFmtRd32(Bank64K + pos + 8);
            dataSize = NvFmtRd32(Bank64K + pos + 12);
            if (nameSize == 0u ||
                V3_VAR_HEADER_SIZE > info.StoreSize - pos ||
                nameSize > info.StoreSize - pos - V3_VAR_HEADER_SIZE ||
                dataSize > info.StoreSize - pos - V3_VAR_HEADER_SIZE - nameSize) {
                return 0;
            }
            totalSize = V3_VAR_HEADER_SIZE + nameSize + dataSize;
            pos += totalSize;
        }
        for (uint32_t i = pos; i < info.StoreSize; ++i) {
            if (Bank64K[i] != 0xffu && Bank64K[i] != 0x00u)
                return 0;
        }
    } else if (ExpectedFormat == AppleNvramFormatV1V2) {
        if (!V1V2ParseBank(Bank64K, BankLen, 0u, &info))
            return 0;
        if (info.Status != AppleNvramBankValid || info.Generation != ExpectedGen)
            return 0;
    } else {
        return 0;
    }

    if (RequireBootVolume) {
        APPLE_NVRAM_PARSED single;
        uint8_t decBuf[256];
        const uint8_t *val = NULL;
        uint32_t valLen = 0u;
        if (!AppleNvramParse(Bank64K, BankLen, &single))
            return 0;
        if (single.Format != ExpectedFormat)
            return 0;
        if (!AppleNvramFindVar(Bank64K, BankLen, &single, 1, "boot-volume",
                               &val, &valLen, decBuf, sizeof(decBuf))) {
            return 0;
        }
        if (valLen < 16u)
            return 0;
    }

    return 1;
}

static int
V3BuildNextBank(
    const uint8_t *SrcBank,
    const APPLE_NVRAM_BANK_INFO *SrcInfo,
    uint32_t NewGen,
    int IsSystem,
    const char *Key,
    const uint8_t *NewVal,
    uint32_t NewValLen,
    int RemoveVar,
    uint8_t *OutBank64K
    )
{
    uint32_t storeSize = SrcInfo->StoreSize;
    uint32_t sysLimit = SrcInfo->SystemLimit;
    uint32_t comLimit = SrcInfo->CommonLimit;
    const uint8_t *targetGuid = IsSystem ? kV3SystemGuid : kV3CommonGuid;
    uint32_t keyLen = (uint32_t)NvFmtStrLen(Key);
    uint32_t pos = V3_STORE_HEADER_SIZE;
    uint32_t dstPos = V3_STORE_HEADER_SIZE;
    uint32_t sysUsed = 0u;
    uint32_t comUsed = 0u;
    uint32_t savedAttrs = 0u;

    if (storeSize < V3_STORE_HEADER_SIZE || storeSize > APPLE_NVRAM_BANK_SIZE)
        return 0;

    NvFmtFill(OutBank64K, 0xffu, APPLE_NVRAM_BANK_SIZE);
    NvFmtCopy(OutBank64K, SrcBank, V3_STORE_HEADER_SIZE);
    NvFmtWr32(OutBank64K + 8u, NewGen);

    while (pos + V3_VAR_HEADER_SIZE <= storeSize) {
        int empty = 1;
        uint16_t startId;
        uint8_t state;
        uint32_t attrs;
        uint32_t nameSize;
        uint32_t dataSize;
        const uint8_t *guid;
        uint32_t totalSize;

        for (uint32_t i = 0u; i < V3_VAR_HEADER_SIZE; ++i) {
            if (SrcBank[pos + i] != 0x00u && SrcBank[pos + i] != 0xffu) {
                empty = 0;
                break;
            }
        }
        if (empty)
            break;

        startId = NvFmtRd16(SrcBank + pos);
        if (startId != V3_VAR_DATA_MAGIC)
            break;

        state = SrcBank[pos + 2];
        attrs = NvFmtRd32(SrcBank + pos + 4);
        nameSize = NvFmtRd32(SrcBank + pos + 8);
        dataSize = NvFmtRd32(SrcBank + pos + 12);
        guid = SrcBank + pos + 16;

        if (nameSize == 0u ||
            V3_VAR_HEADER_SIZE > storeSize - pos ||
            nameSize > storeSize - pos - V3_VAR_HEADER_SIZE ||
            dataSize > storeSize - pos - V3_VAR_HEADER_SIZE - nameSize) {
            return 0;
        }
        totalSize = V3_VAR_HEADER_SIZE + nameSize + dataSize;

        if (state == V3_VAR_ADDED) {
            const uint8_t *recKey = SrcBank + pos + V3_VAR_HEADER_SIZE;
            uint32_t recKeyLen = nameSize;
            if (recKeyLen > 0u && recKey[recKeyLen - 1u] == 0u)
                recKeyLen--;

            if (NvFmtMemEq(guid, targetGuid, 16u) && KeyEqLit(recKey, recKeyLen, Key)) {
                savedAttrs = attrs;
            } else {
                if (totalSize > storeSize - dstPos)
                    return 0;
                if (NvFmtMemEq(guid, kV3SystemGuid, 16u)) {
                    if (sysLimit != 0u && totalSize > sysLimit - sysUsed)
                        return 0;
                    sysUsed += totalSize;
                } else if (NvFmtMemEq(guid, kV3CommonGuid, 16u)) {
                    if (comLimit != 0u && totalSize > comLimit - comUsed)
                        return 0;
                    comUsed += totalSize;
                }
                /* Copy verbatim to preserve original GUID (incl. vendor GUIDs) and attrs. */
                NvFmtCopy(OutBank64K + dstPos, SrcBank + pos, totalSize);
                dstPos += totalSize;
            }
        }
        pos += totalSize;
    }

    if (!RemoveVar) {
        uint32_t nameSize = keyLen + 1u;
        uint32_t totalSize;
        if (nameSize > APPLE_NVRAM_BANK_SIZE - V3_VAR_HEADER_SIZE ||
            NewValLen > APPLE_NVRAM_BANK_SIZE - V3_VAR_HEADER_SIZE - nameSize) {
            return 0;
        }
        totalSize = V3_VAR_HEADER_SIZE + nameSize + NewValLen;
        if (totalSize > storeSize - dstPos)
            return 0;
        if (IsSystem) {
            if (sysLimit != 0u && totalSize > sysLimit - sysUsed)
                return 0;
            sysUsed += totalSize;
        } else {
            if (comLimit != 0u && totalSize > comLimit - comUsed)
                return 0;
            comUsed += totalSize;
        }

        NvFmtWr16(OutBank64K + dstPos + 0u, V3_VAR_DATA_MAGIC);
        OutBank64K[dstPos + 2u] = V3_VAR_ADDED;
        OutBank64K[dstPos + 3u] = 0u;
        NvFmtWr32(OutBank64K + dstPos + 4u, savedAttrs);
        NvFmtWr32(OutBank64K + dstPos + 8u, nameSize);
        NvFmtWr32(OutBank64K + dstPos + 12u, NewValLen);
        NvFmtCopy(OutBank64K + dstPos + 16u, targetGuid, 16u);
        NvFmtWr32(OutBank64K + dstPos + 32u,
                  NewValLen > 0u ? AppleNvramCrc32(NewVal, NewValLen) : AppleNvramCrc32((const uint8_t *)"", 0u));
        NvFmtCopy(OutBank64K + dstPos + V3_VAR_HEADER_SIZE, (const uint8_t *)Key, keyLen);
        OutBank64K[dstPos + V3_VAR_HEADER_SIZE + keyLen] = 0u;
        if (NewValLen > 0u)
            NvFmtCopy(OutBank64K + dstPos + V3_VAR_HEADER_SIZE + nameSize, NewVal, NewValLen);
        dstPos += totalSize;
    }

    return 1;
}

static int
V1V2RebuildSection(
    const uint8_t *SrcSec,
    uint8_t *DstSec,
    size_t SecBytes,
    int IsTargetSection,
    const char *Key,
    const uint8_t *NewVal,
    uint32_t NewValLen,
    int RemoveVar
    )
{
    size_t srcPos = 16u;
    size_t dstPos = 16u;
    size_t keyLen = NvFmtStrLen(Key);

    if (SecBytes < 16u)
        return 0;

    NvFmtCopy(DstSec, SrcSec, 16u);
    NvFmtFill(DstSec + 16u, 0x00u, SecBytes - 16u);

    while (srcPos < SecBytes) {
        size_t zero = srcPos;
        size_t eq;
        while (zero < SecBytes && SrcSec[zero] != 0u)
            zero++;
        if (zero >= SecBytes)
            break;
        eq = srcPos;
        while (eq < zero && SrcSec[eq] != (uint8_t)'=')
            eq++;
        if (eq >= zero)
            break;

        if (!(IsTargetSection && KeyEqLit(SrcSec + srcPos, (uint32_t)(eq - srcPos), Key))) {
            size_t entryLen = (zero - srcPos) + 1u;
            if (entryLen > SecBytes - dstPos)
                return 0;
            NvFmtCopy(DstSec + dstPos, SrcSec + srcPos, entryLen);
            dstPos += entryLen;
        }
        srcPos = zero + 1u;
    }

    if (IsTargetSection && !RemoveVar) {
        size_t escLen = 0u;
        if (keyLen + 2u > SecBytes - dstPos)
            return 0;
        NvFmtCopy(DstSec + dstPos, (const uint8_t *)Key, keyLen);
        dstPos += keyLen;
        DstSec[dstPos++] = (uint8_t)'=';
        if (!V1V2Escape(NewVal, NewValLen, DstSec + dstPos, SecBytes - dstPos - 1u, &escLen))
            return 0;
        dstPos += escLen;
        DstSec[dstPos++] = 0u;
    }

    return 1;
}

static int
V1V2BuildNextBank(
    const uint8_t *SrcBank,
    const APPLE_NVRAM_BANK_INFO *SrcInfo,
    uint32_t NewGen,
    int IsSystem,
    const char *Key,
    const uint8_t *NewVal,
    uint32_t NewValLen,
    int RemoveVar,
    uint8_t *OutBank64K
    )
{
    uint16_t s1Blocks = 0u, s2Blocks = 0u;
    const uint8_t *s1Name = NULL, *s2Name = NULL;
    uint32_t s1NameLen = 0u, s2NameLen = 0u;
    size_t s1Off = 32u, s1Bytes, s2Off, s2Bytes, totalBytes;
    int s1IsSys, s2IsSys;

    if (SrcInfo->StoreSize < 64u || SrcInfo->StoreSize > APPLE_NVRAM_BANK_SIZE)
        return 0;
    if (!ChrpParseHeader(SrcBank + s1Off, NULL, &s1Blocks, &s1Name, &s1NameLen))
        return 0;
    s1Bytes = (size_t)s1Blocks * 16u;
    if (s1Bytes < 16u || s1Bytes > APPLE_NVRAM_BANK_SIZE - s1Off)
        return 0;

    s2Off = s1Off + s1Bytes;
    if (s2Off + 16u > APPLE_NVRAM_BANK_SIZE)
        return 0;
    if (!ChrpParseHeader(SrcBank + s2Off, NULL, &s2Blocks, &s2Name, &s2NameLen))
        return 0;
    s2Bytes = (size_t)s2Blocks * 16u;
    if (s2Bytes < 16u || s2Bytes > APPLE_NVRAM_BANK_SIZE - s2Off)
        return 0;

    totalBytes = s2Off + s2Bytes;
    if (totalBytes > APPLE_NVRAM_BANK_SIZE)
        return 0;

    s1IsSys = ChrpNameEq(s1Name, s1NameLen, "system") ? 1 : 0;
    s2IsSys = ChrpNameEq(s2Name, s2NameLen, "system") ? 1 : 0;

    NvFmtFill(OutBank64K, 0x00u, APPLE_NVRAM_BANK_SIZE);
    NvFmtCopy(OutBank64K, SrcBank, 32u);
    NvFmtWr32(OutBank64K + 20u, NewGen);

    if (!V1V2RebuildSection(SrcBank + s1Off, OutBank64K + s1Off, s1Bytes,
                            s1IsSys == (IsSystem ? 1 : 0),
                            Key, NewVal, NewValLen, RemoveVar)) {
        return 0;
    }
    if (!V1V2RebuildSection(SrcBank + s2Off, OutBank64K + s2Off, s2Bytes,
                            s2IsSys == (IsSystem ? 1 : 0),
                            Key, NewVal, NewValLen, RemoveVar)) {
        return 0;
    }

    NvFmtWr32(OutBank64K + 16u, AppleNvramAdler32(OutBank64K + 20u, totalBytes - 20u));
    return 1;
}

int
AppleNvramBuildNextBank(
    const uint8_t *FullNvram,
    size_t FullLen,
    const APPLE_NVRAM_PARSED *Parsed,
    int IsSystem,
    const char *Key,
    const uint8_t *NewVal,
    uint32_t NewValLen,
    int RemoveVar,
    uint32_t *TargetBankOut,
    uint32_t *NewGenOut,
    uint8_t *OutBank64K,
    size_t OutCap
    )
{
    const APPLE_NVRAM_BANK_INFO *activeInfo;
    uint32_t targetBank;
    uint32_t newGen;
    int ok = 0;

    if (!FullNvram || !Parsed || !Key || Key[0] == '\0' || !OutBank64K ||
        !TargetBankOut || !NewGenOut || OutCap < APPLE_NVRAM_BANK_SIZE) {
        return 0;
    }
    if (Parsed->ValidBanks == 0u || Parsed->BankCount < 2u ||
        Parsed->ActiveBankIndex >= Parsed->BankCount ||
        Parsed->ActiveGeneration == 0xffffffffu) {
        return 0;
    }
    if (!RemoveVar && NewVal == NULL && NewValLen > 0u)
        return 0;

    /* Hard safety rule: never remove system:boot-volume or write a truncated one. */
    if (IsSystem && NvFmtStrLen(Key) == 11u &&
        NvFmtMemEq((const uint8_t *)Key, (const uint8_t *)"boot-volume", 11u)) {
        if (RemoveVar || NewValLen < 16u)
            return 0;
    }

    activeInfo = &Parsed->Banks[Parsed->ActiveBankIndex];
    if (activeInfo->Status != AppleNvramBankValid ||
        (size_t)activeInfo->Offset >= FullLen ||
        APPLE_NVRAM_BANK_SIZE > FullLen - (size_t)activeInfo->Offset) {
        return 0;
    }

    targetBank = (Parsed->ActiveBankIndex + 1u) % Parsed->BankCount;
    newGen = Parsed->ActiveGeneration + 1u;

    if (Parsed->Format == AppleNvramFormatV3) {
        ok = V3BuildNextBank(FullNvram + activeInfo->Offset, activeInfo, newGen,
                             IsSystem ? 1 : 0, Key, NewVal, NewValLen, RemoveVar,
                             OutBank64K);
    } else if (Parsed->Format == AppleNvramFormatV1V2) {
        ok = V1V2BuildNextBank(FullNvram + activeInfo->Offset, activeInfo, newGen,
                               IsSystem ? 1 : 0, Key, NewVal, NewValLen, RemoveVar,
                               OutBank64K);
    } else {
        return 0;
    }

    if (!ok)
        return 0;

    if (!AppleNvramValidateSingleBank(Parsed->Format, OutBank64K,
                                      APPLE_NVRAM_BANK_SIZE, newGen, 1)) {
        return 0;
    }

    *TargetBankOut = targetBank;
    *NewGenOut = newGen;
    return 1;
}
