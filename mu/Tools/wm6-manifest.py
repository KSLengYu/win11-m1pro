#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Check a MacMini2026 (J804 M1) or MacBookPro2026 (J804 windows) FD build and
write its hand-over manifest.

Host-only. Checks:
  * FD layout: exactly 0x1E00000 bytes, arm64 Image header magic at 0x38,
    image_size at 0x10 equal to the file size, an FV signature at 0x8028.
  * No build-host paths in any PE of the build output or in the uncompressed
    FVMAIN (the FD itself is LZMA-compressed, so it is not scanned directly).
Writes MANIFEST.txt and manifest.json next to the FD:
  sha256, POSIX cksum, size, git commit and dirty state, every submodule's
  HEAD (it must equal the superproject's gitlink and be clean: the fork
  changes live in AppleSiliconPkg/Override, not in the submodules), the
  sha256 of every tracked file under AppleSiliconPkg/Override (the
  build-time Override/Generated tree is derived and left out), the build
  flags the build script passed
  (--build-flag NAME=VALUE), marker strings found
  in the PE files, the FVMAIN and FVMAIN_COMPACT file GUID/type/name lists,
  the startup.nsh that the FV carries and, for the windows profile, the ACPI
  tables the build produced and the FV carries (signature, length, sha256).
Exit status is non-zero if any check fails.
"""
import argparse
import hashlib
import json
import pathlib
import re
import struct
import subprocess
import sys
import uuid

FD_SIZE = 0x1E00000

# Strings that must never appear in a shipped binary.
PATH_PATTERNS = [b'/Users/', b'/private/tmp', b'/private/var', b'/Volumes/',
                 b'/home/', b'/var/folders/']

# Marker strings looked up in the PE files (ASCII and UTF-16LE).
MARKERS = {
    'common': [
        'J873-MU-005',
        'J873_PROBE_READY',
        'J873_PROBE_DONE',
        'timer reflection disabled',
    ],
    'j804-m1': [
        'J804-MU-M1-001',
        'J804_M1: untrimmed RAM top',
        'J804_M1: reserved',
        'J804_M1: chainload firmware block',
        'J804_M1_CHECKPOINT_DXE',
    ],
    'j804-windows': [
        'J804-MU-WIN-001',
        'J804_M1: untrimmed RAM top',
        'J804_M1: reserved',
        'J804_M1: chainload firmware block',
        'J804_M1: boot hand-off copies checked',
        'J804_WINDOWS: boot hand-off sources',
        'J804_M1_CHECKPOINT_DXE',
        'J804_WINDOWS_ACPI',
        'J804_PROBE_READY',
        'J804_PROBE_DONE',
        'J804 reset: EL2, restarting through WD1',
        'SmbiosInfoDxe: ADT identity',
    ],
}
# Common markers that belong to the J873 probe; not in the windows profile.
J873_ONLY = {'J873-MU-005', 'J873_PROBE_READY', 'J873_PROBE_DONE'}
# ACPI signatures the windows profile must produce, and those it must not.
ACPI_REQUIRED = {'DSDT', 'FACP', 'APIC', 'GTDT'}
# The windows profile's DBG2 (and the DSDT's COM0) exist only in a
# J804_WINDOWS_VUART=TRUE build; a manifest must not let the two FDs be confused.
VUART_FLAG = 'J804_WINDOWS_VUART'
# The D1 AHCI build (J804_WINDOWS_AHCI=TRUE): Device (\_SB.AHC0) in the DSDT,
# the raw contract marker at FD offset 0x110 ("J804AHC1", ABAR >> 12, GSIV;
# J804Windows.h) and these FVMAIN drivers. A non-AHCI FD has none of them and
# 0xFF at the marker offset.
AHCI_FLAG = 'J804_WINDOWS_AHCI'
AHCI_FD_MARKER_OFFSET = 0x110
AHCI_FD_MARKER = b'J804AHC1' + struct.pack('<II', 0xF40000000 >> 12, 990)
AHCI_FV_DRIVERS = ('NonDiscoverablePciDeviceDxe', 'SataController', 'AtaAtapiPassThruDxe',
                   'AtaBusDxe', 'CarrierAhciDxe')
# CarrierAhciDxe is shared by the boards and prints "<board>_WINDOWS_AHCI" from a
# "%a_WINDOWS_AHCI" format string, so the PE carries only the board-free part.
AHCI_MARKERS = ['_WINDOWS_AHCI: BootNext=Boot', '_WINDOWS_AHCI refused']
# The D4 USB build (J804_WINDOWS_USB=TRUE): Device (\_SB.XHC1) in its own
# platform SSDT (OEM table ID J804XHC1), never in the DSDT; the raw contract
# marker at FD offset 0x120 ("J804USB1", xHCI base >> 12, GSIV; J804Windows.h)
# and J804XhciAcpiDxe, which installs the SSDT only with the /chosen USB
# handshake. A non-USB FD has none of them and 0xFF at the marker offset.
USB_FLAG = 'J804_WINDOWS_USB'
USB_FD_MARKER_OFFSET = 0x120
USB_FD_MARKER = b'J804USB1' + struct.pack('<II', 0x40A430000 >> 12, 995)
USB3_FD_MARKER_OFFSET = 0x130
USB3_FD_MARKER = b'J804USB3' + struct.pack('<II', 0x412430000 >> 12, 997)
USB_SSDT_OEM_TABLE_ID = b'J804XHC1'
USB3_SSDT_OEM_TABLE_ID = b'J804XHC3'
USB_FV_DRIVERS = ('J804XhciAcpiDxe',)
USB_MARKERS = ['J804_WINDOWS_USB: XHC1 published', 'J804_WINDOWS_USB refused']
# The G0 GPU build (J804_WINDOWS_GPU=TRUE): Device (\_SB.GPU0) in its own
# platform SSDT template (OEM table ID J804GPU0), never in the DSDT, carrying
# each patch sentinel of J804GpuHandoff.h exactly once (J804GpuAcpiDxe
# replaces them from the carrier's handoff page); J804GpuAcpiDxe; PrePi's
# pool carve. No FD marker: the launcher reads none for the GPU.
GPU_FLAG = 'J804_WINDOWS_GPU'
GPU_SSDT_OEM_TABLE_ID = b'J804GPU0'
GPU_FV_DRIVERS = ('J804GpuAcpiDxe',)
GPU_MARKERS = ['J804_WINDOWS_GPU: GPU0 published', 'J804_WINDOWS_GPU refused',
               'J804_WINDOWS_GPU: pool']
GPU_HID = b'AGHN0001'
GPU_SENTINELS = ([0x5AA5000000000000 | (k << 40) for k in range(1, 5)]
                 + [0x5A00000000 | (k << 28) for k in range(1, 5)]
                 + [(0x5AA5000000000000 | (k << 40)) + (0x5A00000000 | (k << 28)) - 1
                    for k in range(1, 5)]
                 + [0x5AA5A55A5AA5A55A])
# The I0 input build (J804_WINDOWS_INPUT=TRUE): Device (\_SB.INP0) in its own
# platform SSDT (OEM table ID J804INP0), never in the DSDT, with _HID NTAS2040;
# the raw contract marker at FD offset 0x140 ("J804INP1", page >> 12, GSIV;
# J804Windows.h) and J804InputAcpiDxe, which installs the SSDT only with the
# /chosen input handshake. A non-input FD has none of them and 0xFF at the
# marker offset.
INPUT_FLAG = 'J804_WINDOWS_INPUT'
INPUT_FD_MARKER_OFFSET = 0x140
INPUT_FD_MARKER = b'J804INP1' + struct.pack('<II', 0xF50000000 >> 12, 991)
INPUT_SSDT_OEM_TABLE_ID = b'J804INP0'
INPUT_FV_DRIVERS = ('J804InputAcpiDxe',)
INPUT_MARKERS = ['J804_WINDOWS_INPUT: INP0 published', 'J804_WINDOWS_INPUT refused']
INPUT_HID = b'NTAS2040'
# The G6-S scanout build (J804_WINDOWS_SCANOUT=TRUE, needs the GPU build): a
# second J804GPU0 SSDT template, the same table plus resource 5 (the scanout
# page, QWordMemory at 0xF60000000) and resource 6 (Interrupt 992), which
# J804GpuAcpiDxe installs instead of the plain one only with the /chosen
# scanout handshake; the raw contract marker at FD offset 0x150 ("J804SCN1",
# page >> 12, GSIV; J804Windows.h). A non-scanout FD has 0xFF there and one
# J804GPU0 SSDT (or none).
SCANOUT_FLAG = 'J804_WINDOWS_SCANOUT'
SCANOUT_FD_MARKER_OFFSET = 0x150
SCANOUT_FD_MARKER = b'J804SCN1' + struct.pack('<II', 0xF60000000 >> 12, 992)
SCANOUT_MARKERS = ['J804_WINDOWS_SCANOUT: page', 'J804_WINDOWS_SCANOUT refused']
SCANOUT_PAGE = struct.pack('<Q', 0xF60000000)
# ACPI 6.4 6.4.3.6 Extended Interrupt Descriptor: 0x89, length 6, flags, one
# interrupt, then the GSIV.
SCANOUT_IRQ = struct.pack('<I', 992)
# Gated J804 Apple N1 wireless bus SSDT (OEM table ID AURA804N, _HID AURA8040):
# always carried in FVMAIN, installed at runtime by J804N1AcpiDxe only when
# /chosen/aura,windows-n1-v1 and the guarded EL2 census readbacks validate.
N1_SSDT_OEM_TABLE_ID = b'AURA804N'
N1_FV_DRIVERS = ('J804N1AcpiDxe',)
N1_HID = b'AURA8040'
# Gated J804 Borealis Audio (NTAS0081), FaceTime ISP (AURA8190), and Touch ID
# (NTAS00B0) SSDTs: carried in FVMAIN and installed at runtime by
# J804MediaAcpiDxe only when Aura EL2 J8MEDCAP reports them ready.
AUDIO_SSDT_OEM_TABLE_ID = b'J804AUD0'
ISP_SSDT_OEM_TABLE_ID = b'J804ISP0'
MESA_SSDT_OEM_TABLE_ID = b'J804MES0'
MESA_HID = b'NTAS00B0'
SDXC_SSDT_OEM_TABLE_ID = b'J804SDXC'
ANE_SSDT_OEM_TABLE_ID = b'J804ANE0'
# DBG2's namespace string for the vUART (ASCII, NUL-terminated; ACPI 6.4 DBG2
# Device Information structure, NamespaceString).
DBG2_COM0 = b'\\_SB.COM0\0'
# AML encodings (ACPI 6.4 spec, section 20.2): ScopeOp 0x10 and DeviceOp
# 0x5B 0x82, each followed by a PkgLength (lead byte bits 7:6 = number of
# extra bytes) that covers itself and the rest of the object. iasl writes
# Scope (\_SB) at the table's root as the relative name _SB_ (no root prefix).
AML_SCOPE = re.compile(rb'\x10([\x00-\x3f]|[\x40-\x7f].|[\x80-\xbf]..|[\xc0-\xff]...)(\\?)_SB_', re.S)
AML_DEVICE = re.compile(rb'\x5b\x82([\x00-\x3f]|[\x40-\x7f].|[\x80-\xbf]..|[\xc0-\xff]...)'
                        rb'([A-Z_][A-Z0-9_]{3})', re.S)

FFS_TYPES = {
    0x01: 'RAW', 0x02: 'FREEFORM', 0x03: 'SEC', 0x04: 'PEI_CORE',
    0x05: 'DXE_CORE', 0x06: 'PEIM', 0x07: 'DRIVER', 0x08: 'COMBINED',
    0x09: 'APPLICATION', 0x0A: 'MM', 0x0B: 'FV_IMAGE', 0x0C: 'COMBINED_MM_DXE',
    0x0D: 'MM_CORE', 0x0E: 'MM_STANDALONE', 0x0F: 'MM_CORE_STANDALONE',
    0xF0: 'PAD',
}
SECTION_UI = 0x15
SECTION_RAW = 0x19


def guid_str(raw):
    return str(uuid.UUID(bytes_le=bytes(raw))).upper()


def parse_sections(data):
    sections = []
    off = 0
    while off + 4 <= len(data):
        size = data[off] | (data[off + 1] << 8) | (data[off + 2] << 16)
        stype = data[off + 3]
        hdr = 4
        if size == 0xFFFFFF:
            size = struct.unpack_from('<I', data, off + 4)[0]
            hdr = 8
        if size < hdr:
            break
        sections.append((stype, data[off + hdr:off + size]))
        off = (off + size + 3) & ~3
    return sections


def parse_fv(fv):
    if fv[0x28:0x2C] != b'_FVH':
        raise ValueError('no _FVH signature')
    fv_len = struct.unpack_from('<Q', fv, 0x20)[0]
    hdr_len = struct.unpack_from('<H', fv, 0x30)[0]
    ext_off = struct.unpack_from('<H', fv, 0x34)[0]
    off = hdr_len
    if ext_off:
        ext_size = struct.unpack_from('<I', fv, ext_off + 16)[0]
        off = ext_off + ext_size
    off = (off + 7) & ~7
    files = []
    while off + 0x18 <= min(fv_len, len(fv)):
        name = fv[off:off + 16]
        if fv[off:off + 0x18] == b'\xff' * 0x18:
            break       # free space (a pad file also has an all-0xFF name)
        ftype = fv[off + 0x12]
        attrs = fv[off + 0x13]
        size = fv[off + 0x14] | (fv[off + 0x15] << 8) | (fv[off + 0x16] << 16)
        hdr = 0x18
        if attrs & 0x01:
            size = struct.unpack_from('<Q', fv, off + 0x18)[0]
            hdr = 0x20
        if size < hdr:
            break
        body = fv[off + hdr:off + size]
        ui = ''
        raw = None
        if ftype != 0xF0:
            for stype, sdata in parse_sections(body):
                if stype == SECTION_UI:
                    ui = sdata.decode('utf-16-le', 'replace').rstrip('\0')
                elif stype == SECTION_RAW and raw is None:
                    raw = sdata
        files.append(dict(guid=guid_str(name),
                          type=FFS_TYPES.get(ftype, hex(ftype)),
                          name=ui, size=size, raw=raw))
        off = (off + size + 7) & ~7
    return files


def aml_pkg_length(raw):
    lead = raw[0]
    extra = lead >> 6
    if extra == 0:
        return lead & 0x3F
    value = lead & 0x0F
    for i in range(extra):
        value |= raw[1 + i] << (4 + 8 * i)
    return value


def aml_extents(regex, blob):
    """(name, start, end) of each object regex matches; end from its PkgLength."""
    out = []
    for m in regex.finditer(blob):
        name = m.group(2).decode()
        start = m.start(1)           # PkgLength counts from its own first byte
        out.append((name, m.start(), start + aml_pkg_length(m.group(1))))
    return out


def dsdt_has_sb_com0(dsdt):
    """True if the DSDT AML declares Device (COM0) directly in Scope (\\_SB)."""
    return dsdt_has_sb_device(dsdt, 'COM0')


def dsdt_has_sb_device(dsdt, wanted):
    """True if the DSDT AML declares Device (wanted) directly in Scope (\\_SB)."""
    found = aml_extents(AML_SCOPE, dsdt)
    devices = aml_extents(AML_DEVICE, dsdt)
    # \_SB_ anywhere, or _SB_ only at the root (not inside another object).
    scopes = [(n, s, e) for n, s, e in found
              if n == '\\' or not any(s2 < s and e <= e2 for _, s2, e2 in found + devices)]
    for name, start, end in devices:
        if name != wanted:
            continue
        in_sb = any(s <= start and end <= e for _, s, e in scopes)
        nested = any(s < start and end <= e for n, s, e in devices if (n, s) != (name, start))
        if in_sb and not nested:
            return True
    return False


OVERRIDE_ROOT = 'Silicon/Apple/AppleSiliconPkg/Override'


def override_states(root):
    """sha256 of each tracked file under the Override tree (Generated/ excluded)."""
    listing = subprocess.check_output(
        ['git', '-C', str(root), 'ls-files', '-z', '--', OVERRIDE_ROOT]).split(b'\0')
    out = []
    for raw in sorted(p for p in listing if p):
        path = raw.decode()
        if path.startswith(OVERRIDE_ROOT + '/Generated/'):
            continue
        out.append(dict(path=path[len(OVERRIDE_ROOT) + 1:],
                        sha256=hashlib.sha256((root / path).read_bytes()).hexdigest()))
    return out


def submodule_states(root):
    """Each submodule's path, gitlink, HEAD and, if dirty, the sha256 of `git diff`."""
    out = []
    listing = subprocess.check_output(['git', '-C', str(root), 'ls-files', '-s'], text=True)
    for line in listing.splitlines():
        meta, _, path = line.partition('\t')
        if not meta.startswith('160000 '):
            continue
        gitlink = meta.split()[1]
        sub = root / path
        if not (sub / '.git').exists():
            out.append(dict(path=path, gitlink=gitlink, head=None, diff_sha256=None))
            continue
        head = subprocess.check_output(['git', '-C', str(sub), 'rev-parse', 'HEAD'],
                                       text=True).strip()
        diff = subprocess.check_output(['git', '-C', str(sub), 'diff', 'HEAD'])
        untracked = subprocess.check_output(['git', '-C', str(sub), 'ls-files', '--others',
                                             '--exclude-standard'], text=True).split()
        out.append(dict(path=path, gitlink=gitlink, head=head,
                        diff_sha256=hashlib.sha256(diff).hexdigest() if diff else None,
                        untracked=untracked))
    return out


def posix_cksum(path):
    out = subprocess.check_output(['cksum', str(path)], text=True).split()
    return int(out[0]), int(out[1])


def find_strings(blob, needle):
    return needle.encode() in blob or needle.encode('utf-16-le') in blob


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument('--source-root', required=True, type=pathlib.Path)
    ap.add_argument('--build-dir', required=True, type=pathlib.Path)
    ap.add_argument('--fd', required=True, type=pathlib.Path)
    ap.add_argument('--profile', required=True)
    ap.add_argument('--out', required=True, type=pathlib.Path)
    ap.add_argument('--build-flag', action='append', default=[], metavar='NAME=VALUE',
                    help='a build define the script passed (recorded; repeatable)')
    args = ap.parse_args()
    failures = []
    flags = {}
    for item in args.build_flag:
        name, sep, value = item.partition('=')
        if not sep or not name or name in flags:
            ap.error(f'bad or repeated --build-flag {item!r}')
        flags[name] = value

    data = args.fd.read_bytes()
    if len(data) != FD_SIZE:
        failures.append(f'FD size 0x{len(data):x} != 0x{FD_SIZE:x}')
    if data[0x38:0x3C] != b'ARM\x64':
        failures.append('FD has no arm64 Image magic at 0x38')
    if struct.unpack_from('<Q', data, 0x10)[0] != len(data):
        failures.append('FD image_size at 0x10 does not match the file size')
    if data[0x8028:0x802C] != b'_FVH':
        failures.append('FD has no FV at 0x8000')
    crc, csize = posix_cksum(args.fd)

    # Every PE the build produced, plus the uncompressed FVMAIN.
    pes = sorted(set(args.build_dir.joinpath('AARCH64').rglob('*.efi')) |
                 set(args.build_dir.joinpath('AARCH64').rglob('*.dll')))
    fvmain_path = args.build_dir / 'FV' / 'FVMAIN.Fv'
    scanned = pes + [fvmain_path]
    leaks = []
    for path in scanned:
        # clang targeting windows-msvc may emit __FILE__ with backslashes;
        # folding them also folds the UTF-16 form (0x5C 0x00 -> 0x2F 0x00).
        blob = path.read_bytes().replace(b'\\', b'/')
        for pat in PATH_PATTERNS:
            if pat in blob or pat.decode().encode('utf-16-le') in blob:
                leaks.append(f'{path.relative_to(args.build_dir)}: {pat.decode()}')

    # Markers, by the module that carries them (top-level .efi copies only).
    top = sorted(args.build_dir.joinpath('AARCH64').glob('*.efi'))
    wanted = list(MARKERS['common'])
    if args.profile == 'j804-windows':
        wanted = [m for m in wanted if m not in J873_ONLY]
    if args.profile in ('j804-m1', 'j804-windows'):
        wanted += MARKERS[args.profile]
    ahci = flags.get(AHCI_FLAG, 'FALSE') if args.profile == 'j804-windows' else None
    if ahci == 'TRUE':
        wanted += AHCI_MARKERS
    usb = flags.get(USB_FLAG, 'FALSE') if args.profile == 'j804-windows' else None
    if usb == 'TRUE':
        wanted += USB_MARKERS
    gpu = flags.get(GPU_FLAG, 'FALSE') if args.profile == 'j804-windows' else None
    if gpu == 'TRUE':
        wanted += GPU_MARKERS
    inp = flags.get(INPUT_FLAG, 'FALSE') if args.profile == 'j804-windows' else None
    if inp == 'TRUE':
        wanted += INPUT_MARKERS
    scn = flags.get(SCANOUT_FLAG, 'FALSE') if args.profile == 'j804-windows' else None
    if scn == 'TRUE':
        wanted += SCANOUT_MARKERS
        if gpu != 'TRUE':
            failures.append(f'{SCANOUT_FLAG}=TRUE needs {GPU_FLAG}=TRUE')
    markers = {}
    for marker in wanted:
        markers[marker] = [p.name for p in top if find_strings(p.read_bytes(), marker)]
    if args.profile in ('j804-m1', 'j804-windows'):
        for marker in (MARKERS[args.profile] + (AHCI_MARKERS if ahci == 'TRUE' else [])
                       + (USB_MARKERS if usb == 'TRUE' else [])
                       + (GPU_MARKERS if gpu == 'TRUE' else [])
                       + (INPUT_MARKERS if inp == 'TRUE' else [])):
            if not markers[marker]:
                failures.append(f'marker {marker!r} not found in any PE')

    acpi = []
    if args.profile == 'j804-windows':
        # Only the platform's own tables (the FV also carries RamDiskDxe's
        # SSDT; AppleSiliconPkg's generic GTDT is built but not in the FV),
        # and only those the FV carries: a table left in the build directory
        # by an earlier build with other flags (DBG2) is not in this FD.
        fvmain_blob = fvmain_path.read_bytes()
        for path in sorted(args.build_dir.joinpath('AARCH64', 'MacBookPro2026Pkg').rglob('*')):
            if path.suffix not in ('.aml', '.acpi') or not path.is_file():
                continue
            blob = path.read_bytes()
            if len(blob) < 36 or blob not in fvmain_blob:
                continue
            acpi.append(dict(file=path.name, signature=blob[:4].decode('ascii', 'replace'),
                             length=struct.unpack_from('<I', blob, 4)[0],
                             sha256=hashlib.sha256(blob).hexdigest(), blob=blob))
            for pat in PATH_PATTERNS:
                if pat in blob:
                    leaks.append(f'{path.name}: {pat.decode()}')
        found = {t['signature'] for t in acpi}
        for sig in sorted(ACPI_REQUIRED - found):
            failures.append(f'ACPI table {sig} not built')
        vuart = flags.get(VUART_FLAG)
        if vuart not in ('TRUE', 'FALSE'):
            failures.append(f'--build-flag {VUART_FLAG}=TRUE|FALSE not given')
        elif (vuart == 'TRUE') != ('DBG2' in found):
            failures.append(f'{VUART_FLAG}={vuart} but DBG2 is '
                            + ('built' if 'DBG2' in found else 'not built'))
        # The FV-carried tables only (the list above); one DSDT, one DBG2 at most.
        dsdt = list({t['blob'] for t in acpi if t['signature'] == 'DSDT'})
        dbg2 = list({t['blob'] for t in acpi if t['signature'] == 'DBG2'})
        if len(dsdt) != 1:
            failures.append(f'{len(dsdt)} DSDT tables in FVMAIN, expected exactly 1')
        if len(dbg2) > 1:
            failures.append(f'{len(dbg2)} DBG2 tables in FVMAIN, expected at most 1')
        if vuart in ('TRUE', 'FALSE') and len(dsdt) == 1:
            com0 = dsdt_has_sb_com0(dsdt[0])
            if (vuart == 'TRUE') != com0:
                failures.append(f'{VUART_FLAG}={vuart} but the DSDT '
                                + ('declares' if com0 else 'lacks') + ' Device (\\_SB.COM0)')
        if vuart == 'TRUE' and len(dbg2) == 1 and DBG2_COM0 not in dbg2[0]:
            failures.append('DBG2 does not name \\_SB.COM0')
        if ahci not in ('TRUE', 'FALSE'):
            failures.append(f'--build-flag {AHCI_FLAG}=TRUE|FALSE expected, got {ahci!r}')
        elif len(dsdt) == 1:
            ahc0 = dsdt_has_sb_device(dsdt[0], 'AHC0')
            if (ahci == 'TRUE') != ahc0:
                failures.append(f'{AHCI_FLAG}={ahci} but the DSDT '
                                + ('declares' if ahc0 else 'lacks') + ' Device (\\_SB.AHC0)')
        # XHC1 only ever in the J804XHC1 SSDT, which only a USB build carries;
        # GPU0 only in the J804GPU0 SSDT, which only a GPU build carries;
        # INP0 only in the J804INP0 SSDT, which only an input build carries;
        # N1PC only in the AURA804N SSDT, dynamically gated by J804N1AcpiDxe.
        ssdt = list({t['blob'] for t in acpi if t['signature'] == 'SSDT'})
        for name in ('XHC1', 'GPU0', 'INP0', 'N1PC', 'AOPA', 'ISP0', 'MESA'):
            if len(dsdt) == 1 and dsdt_has_sb_device(dsdt[0], name):
                failures.append(f'the DSDT declares Device (\\_SB.{name}); it belongs in the '
                                'gated SSDT')
        if usb not in ('TRUE', 'FALSE'):
            failures.append(f'--build-flag {USB_FLAG}=TRUE|FALSE expected, got {usb!r}')
        if gpu not in ('TRUE', 'FALSE'):
            failures.append(f'--build-flag {GPU_FLAG}=TRUE|FALSE expected, got {gpu!r}')
        if inp not in ('TRUE', 'FALSE'):
            failures.append(f'--build-flag {INPUT_FLAG}=TRUE|FALSE expected, got {inp!r}')
        wanted_ssdt = {USB_SSDT_OEM_TABLE_ID: ('XHC1', usb, USB_FLAG),
                       USB3_SSDT_OEM_TABLE_ID: ('XHC2', usb, USB_FLAG),
                       GPU_SSDT_OEM_TABLE_ID: ('GPU0', gpu, GPU_FLAG),
                       INPUT_SSDT_OEM_TABLE_ID: ('INP0', inp, INPUT_FLAG),
                       N1_SSDT_OEM_TABLE_ID: ('N1PC', 'TRUE', 'J804_WINDOWS_N1'),
                       AUDIO_SSDT_OEM_TABLE_ID: ('AOPA', 'TRUE', 'J804_WINDOWS_MEDIA'),
                       ISP_SSDT_OEM_TABLE_ID: ('ISP0', 'TRUE', 'J804_WINDOWS_MEDIA'),
                       MESA_SSDT_OEM_TABLE_ID: ('MESA', 'TRUE', 'J804_WINDOWS_MEDIA'),
                       SDXC_SSDT_OEM_TABLE_ID: ('PCI0', 'TRUE', 'J804_WINDOWS_MEDIA'),
                       ANE_SSDT_OEM_TABLE_ID: ('ANE0', 'TRUE', 'J804_WINDOWS_MEDIA')}
        by_id = {}
        for blob in ssdt:
            by_id.setdefault(blob[16:24], []).append(blob)
        for oem_id, blobs in sorted(by_id.items()):
            if oem_id not in wanted_ssdt:
                failures.append(f'FVMAIN carries an unexpected platform SSDT {oem_id!r}')
        if scn not in ('TRUE', 'FALSE'):
            failures.append(f'--build-flag {SCANOUT_FLAG}=TRUE|FALSE expected, got {scn!r}')
        for oem_id, (device, value, flag) in wanted_ssdt.items():
            blobs = by_id.get(oem_id, [])
            want = 2 if oem_id == GPU_SSDT_OEM_TABLE_ID and scn == 'TRUE' else 1
            if value == 'TRUE':
                if len(blobs) != want:
                    failures.append(f'{flag}=TRUE but FVMAIN carries {len(blobs)} '
                                    f'{oem_id.decode()} SSDTs, expected exactly {want}')
                elif not all(dsdt_has_sb_device(b, device) for b in blobs):
                    failures.append(f'{flag}=TRUE but the {oem_id.decode()} SSDT does not '
                                    f'declare Device (\\_SB.{device})')
            elif value == 'FALSE' and blobs:
                failures.append(f'{flag}=FALSE but FVMAIN carries the {oem_id.decode()} SSDT')
        gpu_blobs = by_id.get(GPU_SSDT_OEM_TABLE_ID, [])
        with_scanout = [b for b in gpu_blobs if SCANOUT_PAGE in b and
                        any(b[i:i + 3] == b'\x89\x06\x00' and b[i + 4] == 1 and
                            b[i + 5:i + 9] == SCANOUT_IRQ for i in range(len(b) - 9))]
        if scn == 'TRUE' and len(with_scanout) != 1:
            failures.append(f'{SCANOUT_FLAG}=TRUE but {len(with_scanout)} J804GPU0 SSDTs carry '
                            'the scanout page and Interrupt 992, expected exactly 1')
        if scn == 'FALSE' and with_scanout:
            failures.append(f'{SCANOUT_FLAG}=FALSE but a J804GPU0 SSDT carries the scanout '
                            'resources')
        for blob in gpu_blobs:
            if GPU_HID not in blob:
                failures.append(f'the J804GPU0 SSDT does not carry _HID {GPU_HID.decode()}')
            for sentinel in GPU_SENTINELS:
                count = blob.count(struct.pack('<Q', sentinel))
                if count != 1:
                    failures.append(f'the J804GPU0 SSDT carries sentinel {sentinel:#x} '
                                    f'{count} times, expected exactly once')
        for blob in by_id.get(INPUT_SSDT_OEM_TABLE_ID, [])[:1]:
            if INPUT_HID not in blob:
                failures.append(f'the J804INP0 SSDT does not carry _HID {INPUT_HID.decode()}')
        for blob in by_id.get(N1_SSDT_OEM_TABLE_ID, [])[:1]:
            if N1_HID not in blob:
                failures.append(f'the AURA804N SSDT does not carry _HID {N1_HID.decode()}')
        for blob in by_id.get(MESA_SSDT_OEM_TABLE_ID, [])[:1]:
            if MESA_HID not in blob:
                failures.append(f'the J804MES0 SSDT does not carry _HID {MESA_HID.decode()}')
    if leaks:
        failures.append(f'{len(leaks)} build-host paths in PE files or ACPI tables')

    fvmain = parse_fv(fvmain_path.read_bytes())
    compact = parse_fv(data[0x8000:])
    if ahci in ('TRUE', 'FALSE'):
        marker = data[AHCI_FD_MARKER_OFFSET:AHCI_FD_MARKER_OFFSET + len(AHCI_FD_MARKER)]
        expected = AHCI_FD_MARKER if ahci == 'TRUE' else b'\xff' * len(AHCI_FD_MARKER)
        if marker != expected:
            failures.append(f'{AHCI_FLAG}={ahci} but FD offset 0x{AHCI_FD_MARKER_OFFSET:x} '
                            f'holds {marker.hex()} (expected {expected.hex()})')
        names = {f['name'] for f in fvmain}
        for driver in AHCI_FV_DRIVERS:
            if (ahci == 'TRUE') != (driver in names):
                failures.append(f'{AHCI_FLAG}={ahci} but FVMAIN '
                                + ('carries ' if driver in names else 'lacks ') + driver)
    if usb in ('TRUE', 'FALSE'):
        marker = data[USB_FD_MARKER_OFFSET:USB_FD_MARKER_OFFSET + len(USB_FD_MARKER)]
        expected = USB_FD_MARKER if usb == 'TRUE' else b'\xff' * len(USB_FD_MARKER)
        if marker != expected:
            failures.append(f'{USB_FLAG}={usb} but FD offset 0x{USB_FD_MARKER_OFFSET:x} '
                            f'holds {marker.hex()} (expected {expected.hex()})')
        marker3 = data[USB3_FD_MARKER_OFFSET:USB3_FD_MARKER_OFFSET + len(USB3_FD_MARKER)]
        expected3 = USB3_FD_MARKER if usb == 'TRUE' else b'\xff' * len(USB3_FD_MARKER)
        if marker3 != expected3:
            failures.append(f'{USB_FLAG}={usb} but FD offset 0x{USB3_FD_MARKER_OFFSET:x} '
                            f'holds {marker3.hex()} (expected {expected3.hex()})')
        names = {f['name'] for f in fvmain}
        for driver in USB_FV_DRIVERS:
            if (usb == 'TRUE') != (driver in names):
                failures.append(f'{USB_FLAG}={usb} but FVMAIN '
                                + ('carries ' if driver in names else 'lacks ') + driver)
    if gpu in ('TRUE', 'FALSE'):
        names = {f['name'] for f in fvmain}
        for driver in GPU_FV_DRIVERS:
            if (gpu == 'TRUE') != (driver in names):
                failures.append(f'{GPU_FLAG}={gpu} but FVMAIN '
                                + ('carries ' if driver in names else 'lacks ') + driver)
    if scn in ('TRUE', 'FALSE'):
        marker = data[SCANOUT_FD_MARKER_OFFSET:SCANOUT_FD_MARKER_OFFSET + len(SCANOUT_FD_MARKER)]
        expected = SCANOUT_FD_MARKER if scn == 'TRUE' else b'\xff' * len(SCANOUT_FD_MARKER)
        if marker != expected:
            failures.append(f'{SCANOUT_FLAG}={scn} but FD offset 0x{SCANOUT_FD_MARKER_OFFSET:x} '
                            f'holds {marker.hex()} (expected {expected.hex()})')
    if inp in ('TRUE', 'FALSE'):
        marker = data[INPUT_FD_MARKER_OFFSET:INPUT_FD_MARKER_OFFSET + len(INPUT_FD_MARKER)]
        expected = INPUT_FD_MARKER if inp == 'TRUE' else b'\xff' * len(INPUT_FD_MARKER)
        if marker != expected:
            failures.append(f'{INPUT_FLAG}={inp} but FD offset 0x{INPUT_FD_MARKER_OFFSET:x} '
                            f'holds {marker.hex()} (expected {expected.hex()})')
        names = {f['name'] for f in fvmain}
        for driver in INPUT_FV_DRIVERS:
            if (inp == 'TRUE') != (driver in names):
                failures.append(f'{INPUT_FLAG}={inp} but FVMAIN '
                                + ('carries ' if driver in names else 'lacks ') + driver)
    startup = [f for f in fvmain if f['name'] == 'startup.nsh']
    startup_text = None
    if len(startup) != 1 or startup[0]['raw'] is None:
        failures.append('FVMAIN does not carry exactly one startup.nsh RAW file')
    else:
        startup_text = startup[0]['raw'].decode('utf-8', 'replace')
        if args.profile in ('j804-m1', 'j804-windows') and 'J804_MU_FIRMWARE_READY' not in startup_text:
            failures.append('startup.nsh does not print J804_MU_FIRMWARE_READY')

    root = args.source_root
    commit = subprocess.check_output(['git', '-C', str(root), 'rev-parse', 'HEAD'],
                                     text=True).strip()
    status = subprocess.check_output(['git', '-C', str(root), 'status', '--porcelain'],
                                     text=True).splitlines()
    submodules = submodule_states(root)
    for sub in submodules:
        if sub['head'] is None:
            failures.append(f'submodule {sub["path"]} is not checked out')
        elif sub['head'] != sub['gitlink']:
            failures.append(f'submodule {sub["path"]} is at {sub["head"]}, '
                            f'not its gitlink {sub["gitlink"]}')
        elif sub['diff_sha256']:
            failures.append(f'submodule {sub["path"]} has local changes; fork changes '
                            f'belong in {OVERRIDE_ROOT}')
        elif sub['untracked']:
            failures.append(f'submodule {sub["path"]} has untracked files '
                            f'({len(sub["untracked"])}); the source state is not pinned')
    overrides = override_states(root)
    override_digest = hashlib.sha256(''.join(
        f'{o["sha256"]}  {o["path"]}\n' for o in overrides).encode()).hexdigest()
    for t in acpi:
        del t['blob']

    record = dict(
        schema='wm6.mu-fd-manifest.v1',
        profile=profile_name(args.profile),
        status='BUILT_NOT_HARDWARE_TESTED',
        fd=dict(name=args.fd.name, size=len(data),
                sha256=hashlib.sha256(data).hexdigest(),
                cksum=crc, cksum_size=csize),
        source_commit=commit,
        source_status=status,
        submodules=[{k: v for k, v in s.items() if k != 'untracked'} for s in submodules],
        overrides=overrides,
        override_tree_sha256=override_digest,
        build_flags=flags,
        pe_files_scanned=len(scanned),
        path_leaks=leaks,
        markers=markers,
        acpi_tables=acpi,
        startup_nsh=startup_text,
        fvmain_compact=[{k: v for k, v in f.items() if k != 'raw'} for f in compact],
        fvmain=[{k: v for k, v in f.items() if k != 'raw'} for f in fvmain],
        failures=failures,
    )
    args.out.mkdir(parents=True, exist_ok=True)
    (args.out / 'manifest.json').write_text(json.dumps(record, indent=2) + '\n')

    lines = [
        f'profile        {record["profile"]}',
        f'status         {record["status"]} (built on the host only)',
        f'fd             {args.fd.name}',
        f'size           {len(data)} (0x{len(data):x})',
        f'sha256         {record["fd"]["sha256"]}',
        f'cksum          {crc} {csize}',
        f'source commit  {commit}',
        'source status  ' + ('; '.join(s.strip() for s in status) or 'clean'),
    ]
    for sub in submodules:
        lines.append(f'submodule      {sub["path"]} {sub["head"]} '
                     + (f'diff sha256 {sub["diff_sha256"]}' if sub['diff_sha256'] else 'clean'))
    lines.append(f'overrides      {len(overrides)} files under {OVERRIDE_ROOT}, '
                 f'list sha256 {override_digest}')
    for o in overrides:
        lines.append(f'  {o["sha256"]}  {o["path"]}')
    lines += [
        'build flags    ' + (' '.join(f'{k}={v}' for k, v in flags.items()) or 'none recorded'),
        f'path check     {len(scanned)} PE/FV files scanned, '
        f'{len(leaks)} build-host paths found',
        '',
        'markers (strings in the PE files):',
    ]
    for marker, where in markers.items():
        lines.append(f'  {marker:36} {", ".join(where) if where else "NOT FOUND"}')
    if acpi:
        lines += ['', 'ACPI tables built (signature, length, sha256, file):']
        lines += [f'  {t["signature"]}  {t["length"]:6}  {t["sha256"]}  {t["file"]}' for t in acpi]
    lines += ['', 'startup.nsh (FVMAIN RAW file):']
    lines += ['  ' + line for line in (startup_text or '').splitlines()]
    lines += ['', 'FVMAIN_COMPACT files (GUID, type, UI name):']
    lines += [f'  {f["guid"]}  {f["type"]:12} {f["name"]}' for f in compact]
    lines += ['', f'FVMAIN files ({len(fvmain)}; GUID, type, UI name):']
    lines += [f'  {f["guid"]}  {f["type"]:12} {f["name"]}' for f in fvmain]
    if failures:
        lines += ['', 'FAILURES:'] + ['  ' + f for f in failures]
    (args.out / 'MANIFEST.txt').write_text('\n'.join(lines) + '\n')

    tag = {'j804-m1': 'J804_M1_BUILT',
           'j804-windows': 'J804_WINDOWS_BUILT'}.get(args.profile, 'J873_BASELINE_BUILT')
    if failures:
        for f in failures:
            print('FAIL:', f, file=sys.stderr)
        for leak in leaks[:20]:
            print('  leak:', leak, file=sys.stderr)
        sys.exit(1)
    print(tag, record['fd']['sha256'])


def profile_name(profile):
    return {'j804-m1': 'J804 M1 (J873 native + M1 changes)',
            'j804-windows': 'J804 windows profile (MacBookPro2026Pkg, EL1 under the carrier)',
            'j873-native-baseline': 'J873 native baseline (J804_M1=FALSE)'}.get(profile, profile)


if __name__ == '__main__':
    main()
