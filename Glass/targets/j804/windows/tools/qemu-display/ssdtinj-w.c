/* SPDX-License-Identifier: MIT */
/* QEMU-only UEFI app: reads the GOP framebuffer, patches it into the display SSDT (aml.h,
 * gdsp.asl), installs the SSDT, then chain-loads \EFI\BOOT\BOOTAA64.EFI from the BCD volume.
 * Written from the UEFI specification (boot services, GOP, ACPI table protocol, simple file system). */
typedef unsigned long long u64; typedef unsigned int u32; typedef unsigned short u16; typedef unsigned char u8;
typedef u64 st_t; typedef void *H;
typedef struct { u32 a; u16 b, c; u8 d[8]; } GUID;
typedef struct { u64 sig; u32 rev, size, crc, res; } HDR;
typedef struct { void *reset; st_t (*out)(void *, const u16 *); } CONOUT;
typedef struct { HDR h; u16 *vendor; u32 frev; H cin_h; void *cin; H cout_h; CONOUT *cout; H err_h; void *err; void *rt; void **bs; } ST;
typedef struct { u64 rev; st_t (*open)(void *, void **, const u16 *, u64, u64); st_t (*close)(void *); } FILEP;
typedef struct { u64 rev; st_t (*openvol)(void *, FILEP **); } SFS;
typedef struct { st_t (*install)(void *, const void *, u64, u64 *); } ACPITP;
typedef struct { u32 ver, hres, vres, fmt, mask[4], ppsl; } GOPINFO;
typedef struct { u32 maxmode, mode; GOPINFO *info; u64 infosize, fbbase, fbsize; } GOPMODE;
typedef struct { void *query, *set, *blt; GOPMODE *mode; } GOP;
#include "aml.h"
static const GUID ACPI_TABLE = { 0xffe06bdd, 0x6107, 0x46a6, { 0x7b, 0xb2, 0x5a, 0x9c, 0x7e, 0xc5, 0x27, 0x5c } };
static const GUID SFS_G = { 0x964e5b22, 0x6459, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const GUID DP_G = { 0x09576e91, 0x6d3f, 0x11d2, { 0x8e, 0x39, 0x00, 0xa0, 0xc9, 0x69, 0x72, 0x3b } };
static const GUID GOP_G = { 0x9042a9de, 0x23dc, 0x4a38, { 0x96, 0xfb, 0x7a, 0xde, 0xd0, 0x80, 0x51, 0x6a } };
#define BS(i, T) ((T)st->bs[3 + (i)]) /* 24-byte header = 3 pointers */
static ST *st;
static void say(const u16 *s) { st->cout->out(st->cout, s); }
static void hex(u64 v) { u16 b[20]; int i; for (i = 0; i < 16; i++) { u32 n = (v >> (60 - 4 * i)) & 15; b[i] = n < 10 ? '0' + n : 'a' + n - 10; } b[16] = '\r'; b[17] = '\n'; b[18] = 0; say(b); }
static u8 dpbuf[1024];
#define POOL_PAGES 65536ull /* 256 MiB */
static const u16 BOOTP[] = u"\\EFI\\BOOT\\BOOTAA64.EFI";
static int patch(u64 pat, u64 val, int bytes)
{
	u64 i; int k, n = 0;
	for (i = 0; i + bytes <= sizeof(aml_ssdt); i++) {
		for (k = 0; k < bytes; k++) if (aml_ssdt[i + k] != (u8)(pat >> (8 * k))) break;
		if (k < bytes) continue;
		for (k = 0; k < bytes; k++) aml_ssdt[i + k] = (u8)(val >> (8 * k));
		n++;
	}
	return n;
}
st_t efi_main(H img, ST *systab)
{
	ACPITP *at; GOP *gop; u64 key = 0, n = 0, i, base, size, stride, pool = 0; H *hs = 0; st_t s; int np = 0;
	st = systab;
	s = BS(37, st_t (*)(const GUID *, void *, void **))(&GOP_G, 0, (void **)&gop);
	if (s) { say(u"ssdtinj-w: no GOP "); hex(s); return s; }
	base = gop->mode->fbbase; size = gop->mode->fbsize; stride = (u64)gop->mode->info->ppsl * 4;
	say(u"ssdtinj-w: GOP fb base, size, width, height, stride, format:\r\n");
	hex(base); hex(size); hex(gop->mode->info->hres); hex(gop->mode->info->vres); hex(stride); hex(gop->mode->info->fmt);
	np += patch(0x1111111111111111ull, base, 8);
	np += patch(0x2222222222222222ull, base + size - 1, 8);
	np += patch(0x1111111111111112ull, size, 8);
	np += patch(0x47460001, base & 0xffffffffu, 4);
	np += patch(0x47460002, base >> 32, 4);
	np += patch(0x47460003, size, 4);
	np += patch(0x47460004, gop->mode->info->hres, 4);
	np += patch(0x47460005, gop->mode->info->vres, 4);
	np += patch(0x47460006, stride, 4);
	/* the UMA pool for g18wddm full: reserved memory, never Windows RAM */
	s = BS(2, st_t (*)(u32, u32, u64, u64 *))(0 /* AllocateAnyPages */, 0 /* EfiReservedMemoryType */, POOL_PAGES, &pool);
	if (s) { say(u"ssdtinj-w: AllocatePages "); hex(s); return s; }
	say(u"ssdtinj-w: pool base, pages:\r\n"); hex(pool); hex(POOL_PAGES);
	np += patch(0x5555555555555555ull, pool, 8);
	np += patch(0x7777777777777777ull, pool + POOL_PAGES * 4096 - 1, 8);
	np += patch(0x2222222222222223ull, POOL_PAGES * 4096, 8);
	np += patch(0x47460007, pool & 0xffffffffu, 4);
	np += patch(0x47460008, pool >> 32, 4);
	np += patch(0x47460009, POOL_PAGES, 4);
	say(u"ssdtinj-w: patched fields (want 15) "); hex((u64)np);
	if (np != 15) return 1;
	s = BS(37, st_t (*)(const GUID *, void *, void **))(&ACPI_TABLE, 0, (void **)&at);
	if (s) { say(u"ssdtinj-w: no ACPI table protocol "); hex(s); return s; }
	s = at->install(at, aml_ssdt, sizeof(aml_ssdt), &key);
	say(u"ssdtinj-w: InstallAcpiTable status "); hex(s);
	s = BS(36, st_t (*)(u32, const GUID *, void *, u64 *, H **))(2, &SFS_G, 0, &n, &hs);
	if (s) { say(u"ssdtinj-w: no file systems "); hex(s); return s; }
	for (i = 0; i < n; i++) {
		SFS *fs; FILEP *root, *f; u8 *dp, *e; u64 len, k; H child;
		if (BS(16, st_t (*)(H, const GUID *, void **))(hs[i], &SFS_G, (void **)&fs)) continue;
		if (fs->openvol(fs, &root)) continue;
		if (root->open(root, (void **)&f, u"\\EFI\\Microsoft\\Boot\\BCD", 1, 0)) { root->close(root); continue; }
		f->close(f); root->close(root);
		if (BS(16, st_t (*)(H, const GUID *, void **))(hs[i], &DP_G, (void **)&dp)) continue;
		for (e = dp; !(e[0] == 0x7f && e[1] == 0xff); e += e[2] | (e[3] << 8)) ;
		len = (u64)(e - dp);
		for (k = 0; k < len; k++) dpbuf[k] = dp[k];
		dpbuf[len] = 4; dpbuf[len + 1] = 4; dpbuf[len + 2] = (u8)(4 + sizeof(BOOTP)); dpbuf[len + 3] = 0;
		for (k = 0; k < sizeof(BOOTP); k++) dpbuf[len + 4 + k] = ((const u8 *)BOOTP)[k];
		k = len + 4 + sizeof(BOOTP);
		dpbuf[k] = 0x7f; dpbuf[k + 1] = 0xff; dpbuf[k + 2] = 4; dpbuf[k + 3] = 0;
		say(u"ssdtinj-w: chain-loading BOOTAA64.EFI from the BCD volume\r\n");
		s = BS(22, st_t (*)(u8, H, void *, void *, u64, H *))(0, img, dpbuf, 0, 0, &child);
		if (s) { say(u"ssdtinj-w: LoadImage "); hex(s); continue; }
		s = BS(23, st_t (*)(H, u64 *, u16 **))(child, 0, 0);
		say(u"ssdtinj-w: StartImage returned "); hex(s);
		return s;
	}
	say(u"ssdtinj-w: no BCD volume\r\n");
	return 14;
}
