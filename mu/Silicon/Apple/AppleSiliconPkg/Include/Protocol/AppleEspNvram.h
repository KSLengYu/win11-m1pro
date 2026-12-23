/** @file
  Protocol exposed by AppleEspNvramDxe to synchronize non-volatile UEFI
  variables with a dual-slot CRC32-verified store on the GPT FAT32 ESP
  (\EFI\Aurora\nvram_a.bin and \EFI\Aurora\nvram_b.bin).

  Copyright (c) 2026 Aurora Silicon
  SPDX-License-Identifier: BSD-2-Clause-Patent
**/

#ifndef APPLE_ESP_NVRAM_PROTOCOL_H_
#define APPLE_ESP_NVRAM_PROTOCOL_H_

#define APPLE_ESP_NVRAM_PROTOCOL_GUID \
  { 0x9c4e7b21, 0x6f18, 0x4b93, { 0xa5, 0x3d, 0x22, 0x80, 0x4f, 0xc1, 0x9e, 0x67 } }

typedef struct _APPLE_ESP_NVRAM_PROTOCOL APPLE_ESP_NVRAM_PROTOCOL;

typedef
EFI_STATUS
(EFIAPI *APPLE_ESP_NVRAM_LOAD)(
  IN  APPLE_ESP_NVRAM_PROTOCOL  *This,
  OUT UINTN                     *RestoredCount OPTIONAL
  );

typedef
EFI_STATUS
(EFIAPI *APPLE_ESP_NVRAM_FLUSH)(
  IN  APPLE_ESP_NVRAM_PROTOCOL  *This,
  OUT BOOLEAN                   *WroteToEsp OPTIONAL
  );

struct _APPLE_ESP_NVRAM_PROTOCOL {
  UINT32                 Revision;
  APPLE_ESP_NVRAM_LOAD   Load;
  APPLE_ESP_NVRAM_FLUSH  Flush;
};

#define APPLE_ESP_NVRAM_PROTOCOL_REVISION  1u

extern EFI_GUID  gAppleEspNvramProtocolGuid;

#endif // APPLE_ESP_NVRAM_PROTOCOL_H_
