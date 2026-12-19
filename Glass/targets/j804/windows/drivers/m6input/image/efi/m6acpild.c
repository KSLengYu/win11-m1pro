/* SPDX-License-Identifier: MIT */
/*
 * m6acpild.efi: QEMU-only UEFI loader for the m6input self-test boot.
 *
 * QEMU's aarch64 virt machine does not support -acpitable, so this loader
 * installs the self-test SSDT (image/acpi/ssdt-inp0-selftest.asl: INP0 /
 * NTAS2040, no _CRS) through EFI_ACPI_TABLE_PROTOCOL, then finds
 * \EFI\Microsoft\Boot\bootmgfw.efi on any simple file system and starts it
 * with a proper device path, so Windows Boot Manager finds its BCD.
 * If no Windows Boot Manager is found it returns, and the firmware moves on
 * to its next boot option (used by the loader test in tools/test-efi.sh).
 *
 * Never used on the M6: there Mu installs the real SSDT (with _CRS) only
 * after the carrier handshake. Written from the
 * UEFI 2.x specification. UEFI types are declared here by hand (no EDK2).
 */
#include <stddef.h>
#include <stdint.h>

typedef uint64_t UINTN, EFI_STATUS;
typedef void *EFI_HANDLE;
typedef uint16_t CHAR16;
#define EFIAPI
#define EFI_SUCCESS 0
#define EFI_ERR(n) (0x8000000000000000ULL | (n))
#define EFI_NOT_FOUND EFI_ERR(14)

typedef struct {
	uint32_t a;
	uint16_t b, c;
	uint8_t d[8];
} EFI_GUID;

typedef struct {
	uint64_t Signature;
	uint32_t Revision, HeaderSize, CRC32, Reserved;
} EFI_TABLE_HEADER;

typedef struct _TEXT_OUT {
	void *Reset;
	EFI_STATUS(EFIAPI *OutputString)(struct _TEXT_OUT *This, const CHAR16 *s);
} TEXT_OUT;

typedef struct {
	uint8_t Type, SubType, Length[2];
} EFI_DEVICE_PATH;

/* Boot services: the spec's function table order; unused slots are void *. */
typedef struct {
	EFI_TABLE_HEADER Hdr;
	void *RaiseTPL, *RestoreTPL, *AllocatePages, *FreePages, *GetMemoryMap;
	EFI_STATUS(EFIAPI *AllocatePool)(uint32_t PoolType, UINTN Size, void **Buffer);
	EFI_STATUS(EFIAPI *FreePool)(void *Buffer);
	void *CreateEvent, *SetTimer, *WaitForEvent, *SignalEvent, *CloseEvent, *CheckEvent;
	void *InstallProtocolInterface, *ReinstallProtocolInterface, *UninstallProtocolInterface;
	EFI_STATUS(EFIAPI *HandleProtocol)(EFI_HANDLE h, const EFI_GUID *g, void **i);
	void *Reserved, *RegisterProtocolNotify, *LocateHandle, *LocateDevicePath, *InstallConfigurationTable;
	EFI_STATUS(EFIAPI *LoadImage)(uint8_t BootPolicy, EFI_HANDLE Parent, EFI_DEVICE_PATH *Path, void *Src,
				      UINTN SrcSize, EFI_HANDLE *Image);
	EFI_STATUS(EFIAPI *StartImage)(EFI_HANDLE Image, UINTN *ExitDataSize, CHAR16 **ExitData);
	void *Exit, *UnloadImage, *ExitBootServices, *GetNextMonotonicCount;
	EFI_STATUS(EFIAPI *Stall)(UINTN Microseconds);
	void *SetWatchdogTimer, *ConnectController, *DisconnectController, *OpenProtocol, *CloseProtocol;
	void *OpenProtocolInformation, *ProtocolsPerHandle;
	EFI_STATUS(EFIAPI *LocateHandleBuffer)(uint32_t SearchType, const EFI_GUID *g, void *Key, UINTN *Count,
					       EFI_HANDLE **Buffer);
	EFI_STATUS(EFIAPI *LocateProtocol)(const EFI_GUID *g, void *Registration, void **Interface);
} EFI_BOOT_SERVICES;
_Static_assert(offsetof(EFI_BOOT_SERVICES, AllocatePool) == 24 + 5 * 8, "BS.AllocatePool");
_Static_assert(offsetof(EFI_BOOT_SERVICES, HandleProtocol) == 24 + 16 * 8, "BS.HandleProtocol");
_Static_assert(offsetof(EFI_BOOT_SERVICES, LoadImage) == 24 + 22 * 8, "BS.LoadImage");
_Static_assert(offsetof(EFI_BOOT_SERVICES, Stall) == 24 + 28 * 8, "BS.Stall");
_Static_assert(offsetof(EFI_BOOT_SERVICES, LocateHandleBuffer) == 24 + 36 * 8, "BS.LocateHandleBuffer");
_Static_assert(offsetof(EFI_BOOT_SERVICES, LocateProtocol) == 24 + 37 * 8, "BS.LocateProtocol");

typedef struct {
	EFI_TABLE_HEADER Hdr;
	CHAR16 *FirmwareVendor;
	uint32_t FirmwareRevision;
	EFI_HANDLE ConsoleInHandle;
	void *ConIn;
	EFI_HANDLE ConsoleOutHandle;
	TEXT_OUT *ConOut;
	EFI_HANDLE StandardErrorHandle;
	void *StdErr;
	void *RuntimeServices;
	EFI_BOOT_SERVICES *BootServices;
} EFI_SYSTEM_TABLE;
_Static_assert(offsetof(EFI_SYSTEM_TABLE, ConOut) == 64, "ST.ConOut");
_Static_assert(offsetof(EFI_SYSTEM_TABLE, BootServices) == 96, "ST.BootServices");

typedef struct _ACPI_TABLE_PROTOCOL {
	EFI_STATUS(EFIAPI *InstallAcpiTable)(struct _ACPI_TABLE_PROTOCOL *This, const void *Buffer, UINTN Size,
					     UINTN *TableKey);
	void *UninstallAcpiTable;
} ACPI_TABLE_PROTOCOL;

typedef struct _FILE {
	uint64_t Revision;
	EFI_STATUS(EFIAPI *Open)(struct _FILE *This, struct _FILE **New, const CHAR16 *Name, uint64_t Mode,
				 uint64_t Attr);
	EFI_STATUS(EFIAPI *Close)(struct _FILE *This);
} EFI_FILE;

typedef struct _SFS {
	uint64_t Revision;
	EFI_STATUS(EFIAPI *OpenVolume)(struct _SFS *This, EFI_FILE **Root);
} SIMPLE_FILE_SYSTEM;

static const EFI_GUID acpi_table_guid = { 0xffe06bdd, 0x6107, 0x46a6, { 0x7b, 0xb2, 0x5a, 0x9c, 0x7e, 0xc5, 0x27, 0x5c } };
static const EFI_GUID sfs_guid = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const EFI_GUID dp_guid = { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
#define BY_PROTOCOL 2
#define EFI_LOADER_DATA 2
#define FILE_MODE_READ 1

/* The AML of image/acpi/ssdt-inp0-selftest.asl, generated at build time. */
#include "ssdt_inp0_selftest.h"

static const CHAR16 bootmgr_path[] = u"\\EFI\\Microsoft\\Boot\\bootmgfw.efi";

static EFI_SYSTEM_TABLE *ST;

static void say(const CHAR16 *s)
{
	if (ST->ConOut)
		ST->ConOut->OutputString(ST->ConOut, s);
}

static void say_hex(uint64_t v)
{
	CHAR16 b[19];
	b[0] = u'0';
	b[1] = u'x';
	for (int i = 0; i < 16; i++) {
		unsigned n = (unsigned)(v >> (60 - 4 * i)) & 0xF;
		b[2 + i] = (CHAR16)(n < 10 ? u'0' + n : u'a' + n - 10);
	}
	b[18] = 0;
	say(b);
}

static void copy(void *d, const void *s, UINTN n)
{
	uint8_t *dd = d;
	const uint8_t *ss = s;
	while (n--)
		*dd++ = *ss++;
}

static UINTN dp_size(const EFI_DEVICE_PATH *p) /* bytes up to, not including, the end node */
{
	const uint8_t *s = (const uint8_t *)p, *q = s;
	for (int guard = 0; guard < 64; guard++) {
		const EFI_DEVICE_PATH *n = (const EFI_DEVICE_PATH *)q;
		UINTN len = n->Length[0] | (UINTN)n->Length[1] << 8;
		if (n->Type == 0x7F && n->SubType == 0xFF)
			return (UINTN)(q - s);
		if (len < 4)
			break;
		q += len;
	}
	return 0;
}

/* device path of the volume + MEDIA_FILEPATH(path) + end */
static EFI_DEVICE_PATH *file_path(EFI_DEVICE_PATH *vol)
{
	UINTN head = dp_size(vol), name = sizeof(bootmgr_path), node = 4 + name;
	uint8_t *buf;
	if (ST->BootServices->AllocatePool(EFI_LOADER_DATA, head + node + 4, (void **)&buf) != EFI_SUCCESS)
		return NULL;
	copy(buf, vol, head);
	buf[head + 0] = 0x04; /* MEDIA_DEVICE_PATH */
	buf[head + 1] = 0x04; /* MEDIA_FILEPATH_DP */
	buf[head + 2] = (uint8_t)node;
	buf[head + 3] = (uint8_t)(node >> 8);
	copy(buf + head + 4, bootmgr_path, name);
	buf[head + node + 0] = 0x7F;
	buf[head + node + 1] = 0xFF;
	buf[head + node + 2] = 4;
	buf[head + node + 3] = 0;
	return (EFI_DEVICE_PATH *)buf;
}

EFI_STATUS EFIAPI efi_main(EFI_HANDLE image, EFI_SYSTEM_TABLE *st)
{
	EFI_BOOT_SERVICES *bs = st->BootServices;
	ACPI_TABLE_PROTOCOL *acpi = NULL;
	EFI_HANDLE *hs = NULL;
	UINTN n = 0, key = 0;
	EFI_STATUS s;

	ST = st;
	say(u"M6ACPILD: m6input self-test loader (QEMU only)\r\n");
	s = bs->LocateProtocol(&acpi_table_guid, NULL, (void **)&acpi);
	if (s != EFI_SUCCESS || !acpi) {
		say(u"M6ACPILD: no EFI_ACPI_TABLE_PROTOCOL; not booting Windows\r\n");
		return s ? s : EFI_NOT_FOUND;
	}
	s = acpi->InstallAcpiTable(acpi, ssdt_inp0_selftest_aml, sizeof(ssdt_inp0_selftest_aml), &key);
	say(u"M6ACPILD: InstallAcpiTable(SSDT M6INPST) status ");
	say_hex(s);
	say(u"\r\n");
	if (s != EFI_SUCCESS)
		return s;

	s = bs->LocateHandleBuffer(BY_PROTOCOL, &sfs_guid, NULL, &n, &hs);
	for (UINTN i = 0; s == EFI_SUCCESS && i < n; i++) {
		SIMPLE_FILE_SYSTEM *fs;
		EFI_FILE *root, *f;
		EFI_DEVICE_PATH *vol, *full;
		EFI_HANDLE child;
		if (bs->HandleProtocol(hs[i], &sfs_guid, (void **)&fs) || fs->OpenVolume(fs, &root))
			continue;
		EFI_STATUS o = root->Open(root, &f, bootmgr_path, FILE_MODE_READ, 0);
		if (o == EFI_SUCCESS)
			f->Close(f);
		root->Close(root);
		if (o != EFI_SUCCESS || bs->HandleProtocol(hs[i], &dp_guid, (void **)&vol))
			continue;
		full = file_path(vol);
		if (!full)
			continue;
		say(u"M6ACPILD: starting Windows Boot Manager\r\n");
		if (bs->LoadImage(0, image, full, NULL, 0, &child) == EFI_SUCCESS)
			return bs->StartImage(child, NULL, NULL);
	}
	say(u"M6ACPILD: no \\EFI\\Microsoft\\Boot\\bootmgfw.efi found; returning to the firmware\r\n");
	bs->Stall(1000000);
	return EFI_NOT_FOUND;
}
