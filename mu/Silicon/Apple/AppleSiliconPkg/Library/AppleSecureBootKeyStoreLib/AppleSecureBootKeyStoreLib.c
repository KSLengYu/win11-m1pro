/** @file
  AppleSecureBootKeyStoreLib - Platform Secure Boot key store backed by
  official Microsoft 2011+2023 UEFI certificates and Aurora Silicon PK.

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#include <Uefi.h>
#include <UefiSecureBoot.h>
#include <Library/BaseLib.h>
#include <Library/SecureBootKeyStoreLib.h>

extern CONST UINT8  gAppleSbDefaultPk[];
extern CONST UINTN  gAppleSbDefaultPkSize;
extern CONST UINT8  gAppleSbDefaultKek[];
extern CONST UINTN  gAppleSbDefaultKekSize;
extern CONST UINT8  gAppleSbDefaultDbMsOnly[];
extern CONST UINTN  gAppleSbDefaultDbMsOnlySize;
extern CONST UINT8  gAppleSbDefaultDbMsAnd3p[];
extern CONST UINTN  gAppleSbDefaultDbMsAnd3pSize;

STATIC BOOLEAN                   mInitialized = FALSE;
STATIC SECURE_BOOT_PAYLOAD_INFO  mSecureBootPayloads[2];

/**
  Interface to fetch platform Secure Boot Certificates, each payload
  corresponds to a designated set of db, dbx, dbt, KEK, PK.

  Index 0: L"Microsoft Only"         (Aurora PK, MS KEK 2011+2023, MS Win PCA 2011 + Win UEFI 2023)
  Index 1: L"Microsoft + 3rd Party"  (adds MS UEFI CA 2011+2023 + MS Option ROM 2023)

  @param[out] Keys        Pointer to hold the returned sets of keys.
  @param[out] KeyCount    The number of sets available in the returned Keys.

  @retval EFI_SUCCESS             The Keys are properly fetched.
  @retval EFI_INVALID_PARAMETER   Inputs have NULL pointers.
**/
EFI_STATUS
EFIAPI
GetPlatformKeyStore (
  OUT SECURE_BOOT_PAYLOAD_INFO  **Keys,
  OUT UINT8                     *KeyCount
  )
{
  if ((Keys == NULL) || (KeyCount == NULL)) {
    return EFI_INVALID_PARAMETER;
  }

  if (!mInitialized) {
    mSecureBootPayloads[0].SecureBootKeyName = L"Microsoft Only";
    mSecureBootPayloads[0].KekPtr            = gAppleSbDefaultKek;
    mSecureBootPayloads[0].KekSize           = gAppleSbDefaultKekSize;
    mSecureBootPayloads[0].DbPtr             = gAppleSbDefaultDbMsOnly;
    mSecureBootPayloads[0].DbSize            = gAppleSbDefaultDbMsOnlySize;
    mSecureBootPayloads[0].DbxPtr            = NULL;
    mSecureBootPayloads[0].DbxSize           = 0;
    mSecureBootPayloads[0].DbtPtr            = NULL;
    mSecureBootPayloads[0].DbtSize           = 0;
    mSecureBootPayloads[0].PkPtr             = gAppleSbDefaultPk;
    mSecureBootPayloads[0].PkSize            = gAppleSbDefaultPkSize;

    mSecureBootPayloads[1].SecureBootKeyName = L"Microsoft + 3rd Party";
    mSecureBootPayloads[1].KekPtr            = gAppleSbDefaultKek;
    mSecureBootPayloads[1].KekSize           = gAppleSbDefaultKekSize;
    mSecureBootPayloads[1].DbPtr             = gAppleSbDefaultDbMsAnd3p;
    mSecureBootPayloads[1].DbSize            = gAppleSbDefaultDbMsAnd3pSize;
    mSecureBootPayloads[1].DbxPtr            = NULL;
    mSecureBootPayloads[1].DbxSize           = 0;
    mSecureBootPayloads[1].DbtPtr            = NULL;
    mSecureBootPayloads[1].DbtSize           = 0;
    mSecureBootPayloads[1].PkPtr             = gAppleSbDefaultPk;
    mSecureBootPayloads[1].PkSize            = gAppleSbDefaultPkSize;

    mInitialized = TRUE;
  }

  *Keys     = mSecureBootPayloads;
  *KeyCount = (UINT8)ARRAY_SIZE (mSecureBootPayloads);
  return EFI_SUCCESS;
}
