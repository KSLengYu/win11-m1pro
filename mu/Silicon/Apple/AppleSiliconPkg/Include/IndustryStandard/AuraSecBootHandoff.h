/* SPDX-License-Identifier: MIT */
/*
 * Shared binary ABI for Aurora Windows Secure Boot, SEP CSR Measured Boot,
 * Authenticated UEFI Variable Store pre-staging, and Read-Only SEP Attestation.
 *
 * Mirrored identically across:
 *   - aura:          src/hv/windows/hv_secboot.h
 *   - mu:            Silicon/Apple/AppleSiliconPkg/Include/IndustryStandard/AuraSecBootHandoff.h
 *   - AuroraSilicon: drivers/AppleSepAttest/AppleSepAttestHandoff.h
 *
 * Kept strictly freestanding / packed so EDK2/Mu, Aura, Windows KMDF, and
 * host unit test builds share identical byte layouts and offsets.
 */
#ifndef AURA_SECBOOT_HANDOFF_H_
#define AURA_SECBOOT_HANDOFF_H_

#if defined(_MSC_VER) || defined(__STDC_HOSTED__) || defined(__KERNEL__) || !defined(EFIAPI)
#include <stdint.h>
#include <stddef.h>
typedef uint8_t   AURA_SB_U8;
typedef uint16_t  AURA_SB_U16;
typedef uint32_t  AURA_SB_U32;
typedef uint64_t  AURA_SB_U64;
#define AURA_SB_STATIC_ASSERT(Cond, Msg)  _Static_assert ((Cond), Msg)
#else
#include <Uefi.h>
typedef UINT8     AURA_SB_U8;
typedef UINT16    AURA_SB_U16;
typedef UINT32    AURA_SB_U32;
typedef UINT64    AURA_SB_U64;
#define AURA_SB_STATIC_ASSERT(Cond, Msg)  STATIC_ASSERT ((Cond), Msg)
#endif

#define AURA_WIN_SECBOOT_ADT_PROP         "aura,windows-secboot-v1"
#define AURA_WIN_SECBOOT_ADT_PROP_LEGACY  "aurora,windows-secboot-v1"
#define AURA_WIN_SECBOOT_MAGIC            0x31434553u /* 'SEC1' LE */
#define AURA_WIN_SECBOOT_VERSION          1u
#define AURA_WIN_SECBOOT_HVC_CALL         0x4155525345430000ULL /* "AURSEC\0\0" */
#define AURA_WIN_SECBOOT_HVC_ACK          0x415552534F4B0000ULL /* "AURSOK\0\0" */

/* Reserved memory allocation size for ACPI \_SB.SEC0 handoff copy (64 KiB aligned) */
#define AURA_SECBOOT_HANDOFF_ALLOC_BYTES  (64u * 1024u)

/* Handoff capability and status flags */
#define AURA_SECBOOT_FLAG_STAGE_INFO_VALID  (1u << 0)
#define AURA_SECBOOT_FLAG_SEP_SHMEM_LIVE    (1u << 1)
#define AURA_SECBOOT_FLAG_SEP_XARM_LIVE     (1u << 2)
#define AURA_SECBOOT_FLAG_SEP_SKS_LIVE      (1u << 3)
#define AURA_SECBOOT_FLAG_SEP_PNON_LIVE     (1u << 4)
#define AURA_SECBOOT_FLAG_CSR_OPEN          (1u << 5)
#define AURA_SECBOOT_FLAG_CSR_LOCKED        (1u << 6)
#define AURA_SECBOOT_FLAG_NVSTORE_PRELOAD   (1u << 7)
#define AURA_SECBOOT_FLAG_ENFORCING         (1u << 8)
#define AURA_SECBOOT_FLAG_TBPM_VALID        (1u << 9)
#define AURA_SECBOOT_FLAG_LP_COIH_VALID     (1u << 10)
#define AURA_SECBOOT_FLAG_LPOL_VALID        (1u << 11)
#define AURA_SECBOOT_FLAG_SEP_DEFERRED_J804 (1u << 12)

/* Aura Stage 1/2 policy, state, and flavour enums */
#define AURA_SECBOOT_POLICY_OFF             0u
#define AURA_SECBOOT_POLICY_AUDIT           1u
#define AURA_SECBOOT_POLICY_ENFORCE         2u

#define AURA_SECBOOT_STATE_UNVERIFIED       0u
#define AURA_SECBOOT_STATE_PARTIAL          1u
#define AURA_SECBOOT_STATE_VERIFIED         2u

#define AURA_SECBOOT_FLAVOUR_DEV            0u
#define AURA_SECBOOT_FLAVOUR_SECURE         1u

/* UEFI Secure Boot modes exposed in AuroraBios & handoff */
#define AURA_UEFI_SECBOOT_DISABLED          0u
#define AURA_UEFI_SECBOOT_AUDIT             1u
#define AURA_UEFI_SECBOOT_ENFORCE           2u

/* UEFI Secure Boot key profiles */
#define AURA_UEFI_KEY_PROFILE_NONE          0u
#define AURA_UEFI_KEY_PROFILE_MS_ONLY       1u
#define AURA_UEFI_KEY_PROFILE_MS_AND_3P     2u
#define AURA_UEFI_KEY_PROFILE_CUSTOM        3u

/*
 * EL2 HVC calling convention (hvc #0, ESR_ISS == 0, serialized under HV bhl):
 *   Inputs:  x0 = AURA_WIN_SECBOOT_HVC_CALL, x1 = opcode (0..9), x2..x4 = args
 *   Outputs: x0 = AURA_WIN_SECBOOT_HVC_ACK
 *            x1 = 0 on success, or negative POSIX errno cast to UINT64
 *            x2, x3 = opcode-specific outputs (0 on error unless noted)
 *
 * Per-opcode register assignments:
 *   OP_INFO (0):            in: x2=0, x3=0, x4=0
 *                           out: x2=live_flags (AURA_SECBOOT_FLAG_*),
 *                                x3=((UINT64)mbl_event_count << 32) | mbl_size
 *   OP_EXTEND (1):          in: x2=req_pa (AURA_SECBOOT_EXTEND_REQ), x3=128
 *                           out: x2=new_mbl_size, x3=new_mbl_event_count
 *   OP_LOCK (2):            in: x2=uefi_mode | (setup_mode << 8) | (key_profile << 16),
 *                               x3=uefi_policy_sha384_pa (48B guest PA, or 0)
 *                           out: x2=live_flags, x3=csr_slot_flags (0x06)
 *   OP_READ_MBL (3):        in: x2=out_pa, x3=out_cap
 *                           out: x2=bytes_written, x3=mbl_event_count
 *   OP_READ_PNON (4):       in: x2=pnon_op (0x0E|0x26|0x36|0x3E), x3=out_pa, x4=out_cap
 *                           out: x2=bytes_written, x3=0
 *   OP_READ_LPOL (5):       in: x2=out_pa, x3=out_cap
 *                           out: x2=bytes_written, x3=0
 *   OP_GET_INFO_STRUCT (6): in: x2=out_pa, x3=out_cap (>= 96)
 *                           out: x2=bytes_written (96), x3=0
 *   OP_SKS_ATTEST_DAK (7):  in: x2=req_pa (AURA_SECBOOT_DAK_REQ), x3=64
 *                           out: x2=bytes_written, x3=0
 *   OP_SKS_SYSKEY_PUB (8):  in: x2=req_pa (AURA_SECBOOT_SYSKEY_REQ), x3=80
 *                           out: x2=bytes_written, x3=0
 *   OP_SKS_SYSKEY_CERT (9): in: x2=req_pa (AURA_SECBOOT_SYSKEY_REQ), x3=80
 *                           out: x2=bytes_written, x3=0
 */
#define AURA_SECBOOT_HVC_OP_INFO            0ULL
#define AURA_SECBOOT_HVC_OP_EXTEND          1ULL
#define AURA_SECBOOT_HVC_OP_LOCK            2ULL
#define AURA_SECBOOT_HVC_OP_READ_MBL        3ULL
#define AURA_SECBOOT_HVC_OP_READ_PNON       4ULL
#define AURA_SECBOOT_HVC_OP_READ_LPOL       5ULL
#define AURA_SECBOOT_HVC_OP_GET_INFO_STRUCT 6ULL
#define AURA_SECBOOT_HVC_OP_SKS_ATTEST_DAK  7ULL
#define AURA_SECBOOT_HVC_OP_SKS_SYSKEY_PUB  8ULL
#define AURA_SECBOOT_HVC_OP_SKS_SYSKEY_CERT 9ULL

/* AURMBL01 event types (exact match to aura src/sep_csr.h & verifier.py) */
#define AURA_MBL_EVENT_STAGE1_INFO          1u
#define AURA_MBL_EVENT_STAGE2               2u
#define AURA_MBL_EVENT_UBOOT                3u
#define AURA_MBL_EVENT_DTB                  4u
#define AURA_MBL_EVENT_KERNEL               5u
#define AURA_MBL_EVENT_INITRAMFS            6u
#define AURA_MBL_EVENT_CMDLINE              7u
#define AURA_MBL_EVENT_SECBOOT_POLICY       8u
#define AURA_MBL_EVENT_UKI                  9u

/* Secboot verdicts (exact match to aura src/secboot.h) */
#define AURA_VERDICT_VERIFIED               0u
#define AURA_VERDICT_BAD_FORMAT             1u
#define AURA_VERDICT_UNKNOWN_KEY            2u
#define AURA_VERDICT_BAD_SIGNATURE          3u
#define AURA_VERDICT_ROLLBACK               4u
#define AURA_VERDICT_UNSIGNED               5u
#define AURA_VERDICT_MEASURED               6u
#define AURA_VERDICT_TEST_KEY               7u

/* Mu internal NVRAM policy variable GUID & name: {8A3D5F12-4B7E-4C91-9215-6E3A7C0B44D9} */
#define AURORA_SECBOOT_STATE_GUID_INIT \
  { 0x8a3d5f12, 0x4b7e, 0x4c91, { 0x92, 0x15, 0x6e, 0x3a, 0x7c, 0x0b, 0x44, 0xd9 } }

#define AURORA_SECBOOT_POLICY_VAR_NAME      L"AuroraSecBootPolicy"
#define AURORA_SECBOOT_POLICY_MAGIC         0x50425341u /* 'ASBP' LE */
#define AURORA_SECBOOT_POLICY_VERSION       1u

#if !defined(_MSC_VER) && !defined(__STDC_HOSTED__) && !defined(__KERNEL__) && defined(EFIAPI)
extern EFI_GUID  gAuroraSecBootStateGuid;
#endif

#pragma pack(push, 1)

/* Mu internal NVRAM variable storing desired UEFI Secure Boot mode & key profile */
typedef struct {
  AURA_SB_U32  Magic;       /* AURORA_SECBOOT_POLICY_MAGIC */
  AURA_SB_U32  Version;     /* AURORA_SECBOOT_POLICY_VERSION */
  AURA_SB_U8   Mode;        /* AURA_UEFI_SECBOOT_{DISABLED,AUDIT,ENFORCE} */
  AURA_SB_U8   KeyProfile;  /* AURA_UEFI_KEY_PROFILE_{NONE,MS_ONLY,MS_AND_3P,CUSTOM} */
  AURA_SB_U16  Reserved;
  AURA_SB_U32  Crc32;       /* IEEE CRC32 over bytes [0..12) */
} AURORA_SECBOOT_POLICY_VAR;

/* Extend request passed at guest PA in regs[2] for OP_EXTEND (128 bytes) */
typedef struct {
  AURA_SB_U32  EventType;
  AURA_SB_U32  Verdict;
  AURA_SB_U32  DataLen;
  AURA_SB_U32  Reserved;
  AURA_SB_U8   Sha384[48];
  char         Component[64];
} AURA_SECBOOT_EXTEND_REQ;

/* DAK attestation request passed at guest PA in regs[2] for OP_SKS_ATTEST_DAK (64 bytes) */
typedef struct {
  AURA_SB_U64  OutPa;
  AURA_SB_U32  OutCap;
  AURA_SB_U32  SaltLen;     /* 16..32 */
  AURA_SB_U8   Salt[48];
} AURA_SECBOOT_DAK_REQ;

/* System-key pub/cert request passed at guest PA in regs[2] for OP_SKS_SYSKEY_{PUB,CERT} (80 bytes) */
typedef struct {
  AURA_SB_U64  OutPa;
  AURA_SB_U32  OutCap;
  AURA_SB_U32  Skt;         /* 1=SIK, 2=UIK, 6=OIK, 9=DAK, 10=SDAK */
  AURA_SB_U32  Skg;         /* 1=FACTORY (SIK only), 2=COMMITTED */
  AURA_SB_U32  SaltLen;     /* 0..32 (oskc2 only) */
  AURA_SB_U8   Salt[48];
  AURA_SB_U64  Reserved;
} AURA_SECBOOT_SYSKEY_REQ;

/* Byte-identical to Linux include/uapi/linux/apple_sep_attest.h struct sep_attest_info (96 bytes) */
typedef struct {
  AURA_SB_U32  Version;
  AURA_SB_U32  SksReady;
  AURA_SB_U32  PnonAvailable;
  AURA_SB_U32  MachineRefkeyPresent;
  AURA_SB_U32  HandoffActive;
  AURA_SB_U32  CsrLocked;
  AURA_SB_U32  MblLen;
  AURA_SB_U8   CsrSlotUuid[16];
  AURA_SB_U32  CsrSlotFlags;
  AURA_SB_U8   CsrDigest[48];
} AURA_SEP_ATTEST_INFO;

/* Raw authenticated UEFI variable store A/B envelope (\EFI\Aurora\authvars_{a,b}.bin) (32 bytes) */
#define AURA_AUTHVARS_MAGIC       0x56415241u /* 'ARAV' LE */
#define AURA_AUTHVARS_VERSION     1u
#define AURA_AUTHVARS_STORE_SIZE  0x80000u    /* 512 KiB */

typedef struct {
  AURA_SB_U32  Magic;
  AURA_SB_U32  Version;
  AURA_SB_U64  Generation;
  AURA_SB_U32  StoreSize;
  AURA_SB_U32  PayloadCrc32;
  AURA_SB_U32  Reserved;
  AURA_SB_U32  HeaderCrc32;
} AURA_AUTHVARS_HEADER;

/* Handoff blob at /chosen/aura,windows-secboot-v1 AND ACPI \_SB.SEC0 (_HID "AURASEC0") (368 bytes) */
typedef struct {
  AURA_SB_U32  Magic;
  AURA_SB_U32  Version;
  AURA_SB_U32  TotalSize;
  AURA_SB_U32  Crc32;       /* IEEE CRC32 over bytes [16..TotalSize) */
  AURA_SB_U32  Flags;
  AURA_SB_U8   AuraPolicy;
  AURA_SB_U8   AuraState;
  AURA_SB_U8   Stage1Flavour;
  AURA_SB_U8   Stage2Flavour;
  AURA_SB_U32  AppleSecureBoot;
  AURA_SB_U32  EffectiveSecurityModeAp;
  AURA_SB_U32  MuVerdict;
  AURA_SB_U32  MblSize;
  AURA_SB_U32  MblEventCount;
  AURA_SB_U32  CsrSlotFlags;
  AURA_SB_U32  NvstoreSize;
  AURA_SB_U32  NvstoreGeneration;
  AURA_SB_U64  HvcCall;
  AURA_SB_U64  MblPa;
  AURA_SB_U64  NvstorePa;
  AURA_SB_U64  LpolPa;
  AURA_SB_U32  LpolSize;
  AURA_SB_U32  UefiSecbootMode;
  AURA_SB_U32  UefiSetupMode;
  AURA_SB_U32  UefiKeyProfile;
  AURA_SB_U32  Reserved0;
  AURA_SB_U32  Reserved1;
  AURA_SB_U8   LpCoih[48];
  AURA_SB_U8   Tbpm[48];
  AURA_SB_U8   MuSha384[48];
  AURA_SB_U8   CsrSlotUuid[16];
  AURA_SB_U8   CsrDigest[48];
  AURA_SB_U8   UefiPolicySha384[48];
} AURA_WINDOWS_SECBOOT_HANDOFF;

#pragma pack(pop)

/* Exact ABI size assertions matching frozen shared_secboot_abi.h */
AURA_SB_STATIC_ASSERT (sizeof (AURA_SECBOOT_EXTEND_REQ) == 128u, "AURA_SECBOOT_EXTEND_REQ must be 128 bytes");
AURA_SB_STATIC_ASSERT (sizeof (AURA_SECBOOT_DAK_REQ) == 64u, "AURA_SECBOOT_DAK_REQ must be 64 bytes");
AURA_SB_STATIC_ASSERT (sizeof (AURA_SECBOOT_SYSKEY_REQ) == 80u, "AURA_SECBOOT_SYSKEY_REQ must be 80 bytes");
AURA_SB_STATIC_ASSERT (sizeof (AURA_SEP_ATTEST_INFO) == 96u, "AURA_SEP_ATTEST_INFO must be 96 bytes");
AURA_SB_STATIC_ASSERT (sizeof (AURA_AUTHVARS_HEADER) == 32u, "AURA_AUTHVARS_HEADER must be 32 bytes");
AURA_SB_STATIC_ASSERT (sizeof (AURA_WINDOWS_SECBOOT_HANDOFF) == 368u, "AURA_WINDOWS_SECBOOT_HANDOFF must be 368 bytes");
AURA_SB_STATIC_ASSERT (sizeof (AURORA_SECBOOT_POLICY_VAR) == 16u, "AURORA_SECBOOT_POLICY_VAR must be 16 bytes");

static inline AURA_SB_U32
AuraSecBootCrc32 (
  const AURA_SB_U8  *Data,
  AURA_SB_U32       Length
  )
{
  AURA_SB_U32  Crc = 0xFFFFFFFFu;
  AURA_SB_U32  Index;
  AURA_SB_U32  Bit;

  if ((Data == NULL) && (Length != 0u)) {
    return 0u;
  }

  for (Index = 0; Index < Length; Index++) {
    Crc ^= (AURA_SB_U32)Data[Index];
    for (Bit = 0; Bit < 8u; Bit++) {
      if ((Crc & 1u) != 0u) {
        Crc = (Crc >> 1) ^ 0xEDB88320u;
      } else {
        Crc >>= 1;
      }
    }
  }

  return ~Crc;
}

static inline int
AuraSecBootValidateHandoff (
  const AURA_WINDOWS_SECBOOT_HANDOFF  *Handoff,
  AURA_SB_U32                         BlobLen
  )
{
  AURA_SB_U32  ExpectedCrc;

  if ((Handoff == NULL) || (BlobLen < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF))) {
    return 0;
  }

  if ((Handoff->Magic != AURA_WIN_SECBOOT_MAGIC) ||
      (Handoff->Version != AURA_WIN_SECBOOT_VERSION) ||
      (Handoff->TotalSize < sizeof (AURA_WINDOWS_SECBOOT_HANDOFF)) ||
      (Handoff->TotalSize > BlobLen))
  {
    return 0;
  }

  ExpectedCrc = AuraSecBootCrc32 (
                  (const AURA_SB_U8 *)Handoff + 16u,
                  Handoff->TotalSize - 16u
                  );
  return (ExpectedCrc == Handoff->Crc32) ? 1 : 0;
}

#endif /* AURA_SECBOOT_HANDOFF_H_ */
