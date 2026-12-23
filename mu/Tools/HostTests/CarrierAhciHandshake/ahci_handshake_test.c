// SPDX-License-Identifier: BSD-2-Clause-Patent
//
// Host test of the carrier AHCI handshake (CarrierAhciHandshake.h): the board
// table CarrierAhciDxe selects its row from, the property parser for every
// row, and the J804 wrapper (J804AhciHandshake.h) the J804 platform drivers
// use. The property bytes are built here from the layout written in the
// header, field by field, not from the parser's own code.
//
#include <Base.h>
#include <stdio.h>
#include <string.h>
#include <J804AhciHandshake.h>

static int  failures;

static void
check (int ok, const char *name)
{
  if (!ok) {
    printf ("FAIL %s\n", name);
    failures++;
  } else {
    printf ("ok   %s\n", name);
  }
}

static void
put (UINT8 *p, unsigned off, UINT64 v, unsigned n)
{
  for (unsigned i = 0; i < n; i++) {
    p[off + i] = (UINT8)(v >> (8 * i));
  }
}

static void
build (UINT8 *p, UINT64 abar, UINT64 size, UINT32 gsiv, UINT32 boot, UINT64 sb, UINT64 st)
{
  memset (p, 0xA5, 64);
  put (p, 0x00, abar, 8);
  put (p, 0x08, size, 8);
  put (p, 0x10, gsiv, 4);
  put (p, 0x14, boot, 4);
  put (p, 0x18, sb, 8);
  put (p, 0x20, st, 8);
}

static void
expect (const CARRIER_AHCI_BOARD *b, const char *name, const UINT8 *p, UINTN len, CARRIER_AHCI_HANDSHAKE_STATUS want)
{
  CARRIER_AHCI_HANDSHAKE         out;
  CARRIER_AHCI_HANDSHAKE         zero;
  CARRIER_AHCI_HANDSHAKE_STATUS  got = CarrierAhciParseHandshake (p, len, b, &out);

  memset (&zero, 0, sizeof zero);
  if (got != want) {
    printf ("FAIL %s %s: status %d, want %d\n", b->Name, name, got, want);
    failures++;
  } else if ((got != CarrierAhciHandshakeOk) && (memcmp (&out, &zero, sizeof out) != 0)) {
    printf ("FAIL %s %s: output not cleared on refusal\n", b->Name, name);
    failures++;
  } else {
    printf ("ok   %s %s\n", b->Name, name);
  }
}

static const CARRIER_AHCI_BOARD *
find_tt (const char *tt)
{
  return CarrierAhciBoardFind (tt, strlen (tt) + 1, NULL, 0);
}

static const CARRIER_AHCI_BOARD *
find_compat (const char *compat)
{
  return CarrierAhciBoardFind (NULL, 0, compat, strlen (compat) + 1);
}

// Every parser case of the original J804 test, run against one board row.
static void
parser_cases (const CARRIER_AHCI_BOARD *b)
{
  // The 12 GiB worked example of D1-AHCI-DESIGN.md 4.1.
  const UINT64            sb = 0x1029c000000ULL, st = 0x1059d600000ULL;
  const UINT64            abar = b->AbarBase, size = b->AbarSize;
  const UINT32            gsiv = b->Gsiv;
  UINT8                   p[64];
  CARRIER_AHCI_HANDSHAKE  out;

  build (p, abar, size, gsiv, 0, sb, st);
  expect (b, "40-byte disk", p, 40, CarrierAhciHandshakeOk);
  check ((CarrierAhciParseHandshake (p, 40, b, &out) == CarrierAhciHandshakeOk) && out.HasStore &&
         (out.StoreBase == sb) && (out.StoreTop == st) && (out.Boot == 0) && (out.Gsiv == gsiv) &&
         (out.AbarBase == abar) && (out.AbarSize == size),
         "40-byte fields");

  build (p, abar, size, gsiv, 1, sb, st);
  expect (b, "40-byte ramdisk", p, 40, CarrierAhciHandshakeOk);
  expect (b, "24-byte short form", p, 24, CarrierAhciHandshakeOk);
  check ((CarrierAhciParseHandshake (p, 24, b, &out) == CarrierAhciHandshakeOk) && !out.HasStore &&
         (out.StoreBase == 0) && (out.StoreTop == 0) && (out.Boot == 1),
         "24-byte fields");

  expect (b, "NULL value", NULL, 40, CarrierAhciHandshakeBadLength);
  expect (b, "NULL board", p, 40, CarrierAhciHandshakeOk);  // placeholder, replaced below
  failures -= 0;
  for (UINTN len = 0; len <= 64; len++) {
    if ((len != 24) && (len != 40) &&
        (CarrierAhciParseHandshake (p, len, b, &out) != CarrierAhciHandshakeBadLength))
    {
      printf ("FAIL %s length %u accepted\n", b->Name, (unsigned)len);
      failures++;
    }
  }

  build (p, abar + 0x4000, size, gsiv, 0, sb, st);
  expect (b, "other ABAR", p, 40, CarrierAhciHandshakeBadAbar);
  build (p, abar, size * 2, gsiv, 0, sb, st);
  expect (b, "other ABAR size", p, 40, CarrierAhciHandshakeBadAbar);
  build (p, abar, size, gsiv + 6, 0, sb, st);
  expect (b, "other GSIV", p, 40, CarrierAhciHandshakeBadGsiv);
  build (p, abar, size, gsiv, 2, sb, st);
  expect (b, "boot 2", p, 40, CarrierAhciHandshakeBadBoot);
  build (p, abar, size, gsiv, 0xFFFFFFFF, sb, st);
  expect (b, "boot ~0", p, 40, CarrierAhciHandshakeBadBoot);
  build (p, abar, size, gsiv, 0, st, sb);
  expect (b, "store reversed", p, 40, CarrierAhciHandshakeBadStore);
  build (p, abar, size, gsiv, 0, sb, sb);
  expect (b, "store empty", p, 40, CarrierAhciHandshakeBadStore);
  build (p, abar, size, gsiv, 0, sb + 0x200, st);
  expect (b, "store base unaligned", p, 40, CarrierAhciHandshakeBadStore);
  build (p, abar, size, gsiv, 0, sb, st - 0x1000);
  expect (b, "store top unaligned", p, 40, CarrierAhciHandshakeBadStore);
  build (p, abar, size, gsiv, 0, abar - 0x40000000ULL, abar + size);
  expect (b, "store over ABAR", p, 40, CarrierAhciHandshakeBadStore);
  build (p, abar, size, gsiv, 0, abar + size, abar + 2 * size);
  expect (b, "store right after ABAR", p, 40, CarrierAhciHandshakeOk);

  // Unaligned property value (ADT values are only 4-byte aligned).
  UINT8  shifted[72];
  build (p, abar, size, gsiv, 0, sb, st);
  memcpy (shifted + 4, p, 40);
  expect (b, "value at +4", shifted + 4, 40, CarrierAhciHandshakeOk);
}

int
main (void)
{
  const CARRIER_AHCI_BOARD  *j804, *j815;
  CARRIER_AHCI_HANDSHAKE    out;
  UINT8                     p[64];

  // Board table: target-type is matched exactly, compatible as a prefix.
  j804 = find_tt ("J804");
  j815 = find_tt ("J815");
  check ((j804 != NULL) && (strcmp (j804->Name, "J804") == 0), "J804 by target-type");
  check ((j815 != NULL) && (strcmp (j815->Name, "J815") == 0), "J815 by target-type");
  check (find_compat ("J804AP") == j804, "J804 by compatible J804AP");
  check (find_compat ("J815AP") == j815, "J815 by compatible J815AP");
  check (find_tt ("J813") == NULL, "J813 has no carrier AHCI row");
  check (find_tt ("J8040") == NULL, "target-type J8040 is not J804");
  check (find_tt ("J80") == NULL, "target-type J80 is not J804");
  check (CarrierAhciBoardFind ("J804", 4, NULL, 0) == NULL, "target-type without its NUL is refused");
  check (CarrierAhciBoardFind ("J813", 5, "J815AP", 7) == j815, "unknown target-type falls back to compatible");
  check (CarrierAhciBoardFind (NULL, 0, NULL, 0) == NULL, "no properties, no board");
  check (CarrierAhciBoardFind ("J804", 5, "J815AP", 7) == j804, "target-type wins over compatible");
  if ((j804 == NULL) || (j815 == NULL)) {
    printf ("CARRIER_AHCI_HANDSHAKE_TEST FAIL %d\n", failures);
    return 1;
  }

  // The J804 row is the J804 contract (J804Windows.h); J815 is aura's
  // T8142 AHCI SPI on the same ABAR. Unique ids differ so the two boards'
  // PciIo locations never collide in logs.
  check ((j804->AbarBase == J804_AHCI_BASE) && (j804->AbarSize == J804_AHCI_SIZE) &&
         (j804->Gsiv == J804_GSIV_AHCI),
         "J804 row equals J804Windows.h");
  check ((j815->AbarBase == 0xF40000000ULL) && (j815->AbarSize == 0x4000) && (j815->Gsiv == 972),
         "J815 row: ABAR 0xF40000000/0x4000, GSIV 972");
  check (j804->UniqueId != j815->UniqueId, "unique ids differ");
  check ((strcmp (CARRIER_AHCI_ADT_PROPERTY, J804_AHCI_ADT_PROPERTY) == 0) &&
         (CARRIER_AHCI_ADT_PROPERTY_SIZE == J804_AHCI_ADT_PROPERTY_SIZE) &&
         (CARRIER_AHCI_ADT_PROPERTY_SHORT == J804_AHCI_ADT_PROPERTY_SHORT) &&
         (CARRIER_AHCI_BOOT_DISK == J804_AHCI_BOOT_DISK) &&
         (CARRIER_AHCI_BOOT_RAMDISK == J804_AHCI_BOOT_RAMDISK),
         "property name, sizes and boot values equal J804Windows.h");

  parser_cases (j804);
  parser_cases (j815);

  // A handshake for one board is refused by the other (GSIV differs).
  build (p, 0xF40000000ULL, 0x4000, 972, 0, 0, 0);
  expect (j804, "J815 handshake", p, 24, CarrierAhciHandshakeBadGsiv);
  build (p, 0xF40000000ULL, 0x4000, 990, 0, 0, 0);
  expect (j815, "J804 handshake", p, 24, CarrierAhciHandshakeBadGsiv);
  check (CarrierAhciParseHandshake (p, 24, NULL, &out) == CarrierAhciHandshakeBadLength, "NULL board refused");

  // What aura's J815 launcher writes today: 24 bytes, disk first.
  build (p, 0xF40000000ULL, 0x4000, 972, 0, 0, 0);
  check ((CarrierAhciParseHandshake (p, 24, j815, &out) == CarrierAhciHandshakeOk) && !out.HasStore &&
         (out.Boot == CARRIER_AHCI_BOOT_DISK),
         "J815 24-byte disk handshake");

  // The J804 wrapper checks against J804Windows.h.
  J804_AHCI_HANDSHAKE  j804out;
  build (p, J804_AHCI_BASE, J804_AHCI_SIZE, J804_GSIV_AHCI, 0, 0x1029c000000ULL, 0x1059d600000ULL);
  check ((J804AhciParseHandshake (p, 40, &j804out) == J804AhciHandshakeOk) && j804out.HasStore,
         "J804 wrapper accepts the J804 contract");
  build (p, J804_AHCI_BASE, J804_AHCI_SIZE, 972, 0, 0, 0);
  check (J804AhciParseHandshake (p, 24, &j804out) == CarrierAhciHandshakeBadGsiv,
         "J804 wrapper refuses the J815 GSIV");

  // Overlap helper: half-open ranges.
  check (CarrierAhciRangesOverlap (0, 2, 1, 3) && !CarrierAhciRangesOverlap (0, 2, 2, 4) &&
         !CarrierAhciRangesOverlap (2, 4, 0, 2) && !CarrierAhciRangesOverlap (0, 0, 0, 4) &&
         CarrierAhciRangesOverlap (0, 10, 3, 4),
         "overlap helper");

  printf (failures ? "CARRIER_AHCI_HANDSHAKE_TEST FAIL %d\n" : "CARRIER_AHCI_HANDSHAKE_TEST PASS\n", failures);
  return failures != 0;
}
