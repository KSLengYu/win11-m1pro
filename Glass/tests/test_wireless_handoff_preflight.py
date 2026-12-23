#!/usr/bin/env python3
# SPDX-License-Identifier: MIT

from __future__ import annotations

import copy
import importlib.util
import unittest
from pathlib import Path


ROOT = Path(__file__).resolve().parents[1]
SPEC = importlib.util.spec_from_file_location(
    "wireless_handoff_preflight",
    ROOT / "tools/wireless_handoff_preflight.py",
)
MODULE = importlib.util.module_from_spec(SPEC)
assert SPEC.loader is not None
SPEC.loader.exec_module(MODULE)


def endpoint(bdf: str, vendor: int, device: int) -> dict:
    identity = (device << 16) | vendor
    sample = {
        "identity": identity,
        "vendor_id": vendor,
        "device_id": device,
        "command": 0,
        "capability_walk_complete": True,
        "msi_capability_present": True,
        "msi_enabled": False,
        "msix_enabled": False,
    }
    return {"bdf": bdf, "samples": [copy.deepcopy(sample), copy.deepcopy(sample)]}


#
# These fixtures are the values MEASURED on the J414s target, not invented
# ones.  Source: build/m2-pro-readiness/debug-snapshots/
# wireless-handoff-post_hv_init_post_pcie_init_{pre,post}_handoff*-20260730-092632.json,
# the boot on which m1n1 12b336d8 installed the SID-1 domain successfully.
#
# They used to be synthetic (sid1_tcr=0, all faults 0, port_msi.config exactly
# 0/1, RID slots pre-routed, TTBR at the retired fixed carveout).  Every one of
# those differed from the hardware, which is exactly why two guards asserting
# falsified invariants passed their tests and then blocked a correct handoff on
# silicon.  Keep these agreeing with the captures.
#
J414S_RESERVATION_BASE = 0x103FFFF0000
J414S_RESERVATION_SIZE = 0x10000
J414S_GUEST_MEMORY_TOP = 0x103DB29C000
J414S_PHYSICAL_MEMORY_TOP = 0x10400000000
#: Measured SID-1 TTBR after install: VALID | (0x103ffff0000 >> 14) << 2.
J414S_INSTALLED_TTBR = 0x103FFFF1
#: Measured ERROR residue with the validity FLAG (bit 31) clear: no fault.
J414S_STALE_ERROR = 0x10700000
#: MSICFG with m1n1's own port-bring-up bit 8 set, decoder disabled / enabled.
#: Since m1n1 0bffd646 the decoder is enabled by pcie_init_controller(), i.e.
#: BEFORE the handoff, so 0x101 is now what BOTH captures read.
J414S_MSICFG_DISABLED = 0x100
J414S_MSICFG_ENABLED = 0x101
#: The doorbell m1n1's own port bring-up programs (/arm-io/apcie msi-address).
J414S_MSI_DOORBELL_LOW = 0xFFFFF000
J414S_MSI_DOORBELL_HIGH = 0x0
IDENTITY_MAP = [0x80000000 | index for index in range(32)]


def reservation() -> dict:
    return {
        "base": J414S_RESERVATION_BASE,
        "size": J414S_RESERVATION_SIZE,
        "guest_memory_top": J414S_GUEST_MEMORY_TOP,
        "physical_memory_top": J414S_PHYSICAL_MEMORY_TOP,
    }


def valid_inventory() -> dict:
    """The measured pre-handoff state: rails up, ports routed, DART untouched."""
    return {
        "schema": 3,
        "reservation": reservation(),
        "platform": {
            "chosen_target_type": "",
            "root_target_type": "J414s",
            "chip_id": 0x6020,
            "board_id": 4,
            "model": "Mac14,9",
            "compatible": ["J414sAP", "Mac14,9", "AppleARM"],
        },
        "addresses": {
            "ecam": 0x580000000,
            "port0": 0x594008000,
            "dart0": 0x594000000,
        },
        "functions": [
            endpoint("01:00.0", 0x14E4, 0x4434),
            endpoint("01:00.1", 0x14E4, 0x5F72),
        ],
        # Not routed yet: setup_port0() establishes RID -> SID during the
        # handoff, so an empty table is the correct pre-handoff state.
        "rid_to_sid": [],
        "dart": {
            "log2_page_size": 14,
            "pa_width": 42,
            "sid_count": 16,
            "protect": 0,
            "protect_lock": 0,
            "tlb_command": 0x570B,
            # DART reset default on this silicon: translate-enable with no
            # valid TTBR, which cannot translate anything.
            "sid1_tcr": 1,
            "sid1_ttbr": 0,
            "faults": {
                "error": J414S_STALE_ERROR,
                "address_low": 0x3BFFEFEF,
                "address_high": 0x1E7,
                "streams": 0,
            },
        },
        "port_msi": {
            # Measured: m1n1's pcie_init_controller() now enables the decoder
            # and programs the doorbell before the handoff runs, so the
            # pre-handoff capture is byte-identical to the post-handoff one
            # here.  See wireless-handoff-*-20260731-062122.json.
            "config": J414S_MSICFG_ENABLED,
            "address_low": J414S_MSI_DOORBELL_LOW,
            "address_high": J414S_MSI_DOORBELL_HIGH,
            "maps": list(IDENTITY_MAP),
        },
        "adt_handoff_inputs": {
            "apcie_compatible": ["apcie,t6020"],
            "dart_compatible": ["dart,t8110"],
            "dart_vm_base": "present",
            "chosen_memory_map_properties": [],
        },
    }


def installed_inventory() -> dict:
    """The measured post-handoff state on the same boot."""
    item = valid_inventory()
    item["dart"]["sid1_tcr"] = 1
    item["dart"]["sid1_ttbr"] = J414S_INSTALLED_TTBR
    item["dart"]["tlb_command"] = 0x101
    item["port_msi"]["config"] = J414S_MSICFG_ENABLED
    item["port_msi"]["maps"] = list(IDENTITY_MAP)
    item["rid_to_sid"] = [
        {"index": 0, "raw": 0x80010100, "rid": 0x100, "sid": 1},
        {"index": 1, "raw": 0x80010101, "rid": 0x101, "sid": 1},
    ]
    return item


class WirelessHandoffPreflightTests(unittest.TestCase):
    def evaluate(self, inventory: dict) -> dict:
        return MODULE.evaluate_wireless_handoff(inventory)

    def test_complete_capture_never_authorizes_launch(self) -> None:
        result = self.evaluate(valid_inventory())
        self.assertTrue(result["evidence_complete"])
        self.assertFalse(result["launch_authorized"])
        self.assertEqual(result["blockers"], [])

    def test_every_partial_live_identity_blocks(self) -> None:
        cases = (
            ("chosen_target_type", "J414s", "chosen_target_type_present"),
            ("root_target_type", "", "root_target_not_j414s"),
            ("chip_id", 0x6030, "chip_not_t6020"),
            ("board_id", 5, "board_not_j414s"),
            ("model", "Mac14,10", "model_not_j414s"),
            ("compatible", ["J414sAP", "AppleARM", "Mac14,9"],
             "compatible_not_j414s"),
        )
        for key, value, blocker in cases:
            with self.subTest(key=key):
                item = valid_inventory()
                item["platform"][key] = value
                self.assertIn(blocker, self.evaluate(item)["blockers"])

    def test_invisible_endpoint_blocks(self) -> None:
        item = valid_inventory()
        item["functions"][0]["samples"][0]["identity"] = 0xFFFFFFFF
        self.assertIn("01:00.0_sample0_invisible", self.evaluate(item)["blockers"])

    def test_bus_master_enable_blocks(self) -> None:
        item = valid_inventory()
        item["functions"][1]["samples"][1]["command"] = 0x4
        self.assertIn("01:00.1_sample1_bme_set", self.evaluate(item)["blockers"])

    def test_duplicate_endpoint_bdf_blocks(self) -> None:
        item = valid_inventory()
        item["functions"].append(copy.deepcopy(item["functions"][0]))
        self.assertIn(
            "endpoint_function_count_mismatch", self.evaluate(item)["blockers"]
        )

    def test_enabled_endpoint_msi_blocks(self) -> None:
        item = valid_inventory()
        item["functions"][0]["samples"][1]["msi_enabled"] = True
        self.assertIn("01:00.0_sample1_msi_enabled", self.evaluate(item)["blockers"])

    def test_duplicate_rid_blocks(self) -> None:
        item = valid_inventory()
        entry = {"index": 0, "raw": 0x80010100, "rid": 0x100, "sid": 1}
        item["rid_to_sid"] = [entry, copy.deepcopy(entry)]
        self.assertIn("01:00.0_rid_not_unique", self.evaluate(item)["blockers"])

    def test_unrouted_rids_are_the_expected_pre_handoff_state(self) -> None:
        # setup_port0() establishes RID -> SID during the handoff, so an empty
        # table must not be reported as a problem beforehand.
        item = valid_inventory()
        item["rid_to_sid"] = []
        self.assertEqual(self.evaluate(item)["blockers"], [])

    def test_foreign_rid_routing_still_blocks(self) -> None:
        item = valid_inventory()
        item["rid_to_sid"] = [
            {"index": 0, "raw": 0x80020100, "rid": 0x100, "sid": 2},
        ]
        blockers = self.evaluate(item)["blockers"]
        self.assertIn("01:00.0_sid_not_one", blockers)
        self.assertIn("01:00.0_rid_raw_mismatch", blockers)

    def test_busy_tlb_blocks(self) -> None:
        item = valid_inventory()
        item["dart"]["tlb_command"] = 0x80000000
        self.assertIn("dart_tlb_busy", self.evaluate(item)["blockers"])

    def test_locked_protection_blocks(self) -> None:
        item = valid_inventory()
        item["dart"]["protect_lock"] = 1
        self.assertIn("dart_protected_or_locked", self.evaluate(item)["blockers"])

    def test_stale_fault_blocks(self) -> None:
        item = valid_inventory()
        item["dart"]["faults"]["streams"] = 2
        self.assertIn("dart_fault_streams_nonzero", self.evaluate(item)["blockers"])

    def test_port_msi_foreign_doorbell_blocks(self) -> None:
        """An enabled decoder is fine; one pointed somewhere else is not.

        m1n1 0bffd646 enables the decoder in pcie_init_controller(), before the
        handoff, so "enabled" stopped being evidence of anything.  What still
        has to hold is that the doorbell is m1n1's own -- SID 1 not translating
        (dart_sid1_already_active) is what actually keeps DMA out.
        """
        item = valid_inventory()
        item["port_msi"]["address_low"] = 0xDEAD0000
        self.assertIn("port_msi_doorbell_foreign",
                      self.evaluate(item)["blockers"])

    def test_installed_domain_authorizes_launch_with_bme_clear(self) -> None:
        result = MODULE.evaluate_installed_wireless_handoff(installed_inventory())
        self.assertTrue(result["evidence_complete"])
        self.assertTrue(result["launch_authorized"])
        self.assertEqual(result["blockers"], [])

    def test_installed_domain_rejects_wrong_ttbr(self) -> None:
        item = installed_inventory()
        # One 16 KiB page below the derived reservation.
        item["dart"]["sid1_ttbr"] = J414S_INSTALLED_TTBR - (0x4000 >> 12)
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertFalse(result["launch_authorized"])
        self.assertIn("dart_sid1_ttbr_carveout_mismatch", result["blockers"])

    def test_installed_domain_accepts_the_measured_ttbr(self) -> None:
        # The regression that blocked a correct handoff on hardware: the guard
        # compared the live TTBR against the retired fixed carveout
        # 0x10022000000 instead of the address this boot derived.
        item = installed_inventory()
        self.assertEqual(
            MODULE._decode_ttbr_physical(item["dart"]["sid1_ttbr"]),
            J414S_RESERVATION_BASE,
        )
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertEqual(result["blockers"], [])

    def test_no_hardcoded_carveout_constant_survives(self) -> None:
        source = (ROOT / "tools/wireless_handoff_preflight.py").read_text(
            encoding="utf-8"
        )
        self.assertFalse(hasattr(MODULE, "EXPECTED_CARVEOUT"))
        # The constant may only appear in the comment explaining its removal.
        code = [
            line for line in source.splitlines()
            if "0x10022000000" in line and not line.lstrip().startswith(("#", "*"))
        ]
        self.assertEqual(code, [])

    def test_installed_domain_fails_closed_without_a_derived_reservation(self):
        # No recorded base means nothing to compare the TTBR against; the
        # strongest check in this evaluator must never be silently skipped.
        item = installed_inventory()
        del item["reservation"]
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertFalse(result["launch_authorized"])
        self.assertIn("dart_sid1_ttbr_reservation_unknown", result["blockers"])

    def test_ttbr_check_follows_the_derived_base(self) -> None:
        # A different boot deriving a different base must be accepted, as long
        # as the live TTBR agrees with it.
        item = installed_inventory()
        base = 0x101FFFF0000
        item["reservation"]["base"] = base
        item["dart"]["sid1_ttbr"] = ((base >> 14) << 2) | 1
        self.assertEqual(
            MODULE.evaluate_installed_wireless_handoff(item)["blockers"], [])

    def test_msi_decoder_enable_is_a_bit_test_not_a_word_compare(self) -> None:
        # m1n1's own port bring-up writes 0x100 to MSICFG, so the register
        # reads 0x101 once the handoff enables the decoder.  Requiring the word
        # to equal 1 blocked a correctly enabled decoder on hardware.
        item = installed_inventory()
        item["port_msi"]["config"] = J414S_MSICFG_ENABLED
        self.assertEqual(
            MODULE.evaluate_installed_wireless_handoff(item)["blockers"], [])
        item["port_msi"]["config"] = 0x1
        self.assertEqual(
            MODULE.evaluate_installed_wireless_handoff(item)["blockers"], [])

    def test_installed_domain_rejects_a_disabled_msi_decoder(self) -> None:
        item = installed_inventory()
        item["port_msi"]["config"] = J414S_MSICFG_DISABLED
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertFalse(result["launch_authorized"])
        self.assertIn("port_msi_decoder_not_enabled", result["blockers"])

    def test_preflight_accepts_the_dart_reset_default(self) -> None:
        # TCR = translate-enable with TTBR = 0 is this silicon's reset state and
        # cannot translate anything; only a VALID TTBR means "already active".
        item = valid_inventory()
        item["dart"]["sid1_tcr"] = 1
        item["dart"]["sid1_ttbr"] = 0
        self.assertNotIn("dart_sid1_already_active",
                         self.evaluate(item)["blockers"])

    def test_preflight_rejects_a_live_sid1_domain(self) -> None:
        item = valid_inventory()
        item["dart"]["sid1_ttbr"] = J414S_INSTALLED_TTBR
        self.assertIn("dart_sid1_already_active",
                      self.evaluate(item)["blockers"])

    def test_preflight_rejects_unexpected_tcr_bits(self) -> None:
        item = valid_inventory()
        item["dart"]["sid1_tcr"] = 0x5  # translate-enable | BYPASS_DAPF
        self.assertIn("dart_sid1_already_active",
                      self.evaluate(item)["blockers"])

    def test_preflight_accepts_stale_fault_residue(self) -> None:
        # Same ERROR.FLAG rule the installed evaluator already used; this one
        # never received it and reported three fault blockers on every boot.
        item = valid_inventory()
        item["dart"]["faults"] = {
            "error": J414S_STALE_ERROR,
            "address_low": 0x3BFFEFEF,
            "address_high": 0x1E7,
            "streams": 0,
        }
        self.assertEqual(self.evaluate(item)["blockers"], [])

    def test_preflight_rejects_a_pending_fault(self) -> None:
        item = valid_inventory()
        item["dart"]["faults"]["error"] = 0x80000001
        self.assertIn("dart_fault_pending", self.evaluate(item)["blockers"])

    def test_preflight_accepts_either_decoder_state_from_m1n1(self) -> None:
        """Neither MSICFG polarity is a pre-handoff blocker any more.

        Both are states m1n1's own port bring-up produces depending on which
        m1n1 is paired; the guard that matters is dart_sid1_already_active.
        """
        item = valid_inventory()
        item["port_msi"]["config"] = J414S_MSICFG_DISABLED
        self.assertEqual(self.evaluate(item)["blockers"], [])
        item["port_msi"]["config"] = J414S_MSICFG_ENABLED
        self.assertEqual(self.evaluate(item)["blockers"], [])

    def test_preflight_rejects_an_unreadable_msi_config(self) -> None:
        item = valid_inventory()
        item["port_msi"]["config"] = None
        self.assertIn("port_msi_config_unreadable",
                      self.evaluate(item)["blockers"])

    def test_preflight_accepts_m1n1s_own_msi_identity_map(self) -> None:
        item = valid_inventory()
        item["port_msi"]["maps"] = list(IDENTITY_MAP)
        self.assertEqual(self.evaluate(item)["blockers"], [])
        item["port_msi"]["maps"] = [0] * 32
        self.assertEqual(self.evaluate(item)["blockers"], [])

    def test_preflight_rejects_a_foreign_msi_map(self) -> None:
        item = valid_inventory()
        maps = list(IDENTITY_MAP)
        maps[7] = 0x8000001F
        item["port_msi"]["maps"] = maps
        self.assertIn("port_msi_map_foreign", self.evaluate(item)["blockers"])

    def test_installed_domain_rejects_wrong_platform_identity(self) -> None:
        item = installed_inventory()
        item["platform"]["board_id"] = 5
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertFalse(result["launch_authorized"])
        self.assertIn("board_not_j414s", result["blockers"])

    def test_installed_domain_rejects_bus_mastering(self) -> None:
        item = installed_inventory()
        item["functions"][0]["samples"][1]["command"] = 4
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertFalse(result["launch_authorized"])
        self.assertIn("01:00.0_sample1_bme_set", result["blockers"])

    def test_installed_domain_accepts_stale_fault_metadata(self) -> None:
        item = installed_inventory()
        item["dart"]["faults"] = {
            "error": 0x10700000,
            "address_low": 0xDEADBEEF,
            "address_high": 0x12,
            "streams": 0,
        }
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertTrue(result["launch_authorized"])

    def test_installed_domain_rejects_valid_fault_flag(self) -> None:
        item = installed_inventory()
        item["dart"]["faults"]["error"] = 0x80000001
        result = MODULE.evaluate_installed_wireless_handoff(item)
        self.assertFalse(result["launch_authorized"])
        self.assertIn("dart_fault_pending", result["blockers"])


class MeasuredCaptureReplayTests(unittest.TestCase):
    """Replay the real captures from the target through the evaluators.

    build/ is gitignored, so these skip on a clean checkout.  When the captures
    are present they are the only test here that cannot drift from hardware,
    and they are what proves the two guards this commit fixed now accept a
    handoff the silicon actually performed.
    """

    SNAPSHOTS = ROOT / "build/m2-pro-readiness/debug-snapshots"

    def load(self, needle: str) -> dict:
        import json

        if not self.SNAPSHOTS.is_dir():
            raise unittest.SkipTest("no debug snapshots in this checkout")
        matches = sorted(self.SNAPSHOTS.glob(f"wireless-handoff-*{needle}*.json"))
        if not matches:
            raise unittest.SkipTest(f"no {needle} capture in this checkout")
        item = json.loads(matches[-1].read_text(encoding="utf-8"))
        # Captures taken before the reservation was recorded predate the fix;
        # supply the base this boot provably derived so the TTBR check has its
        # comparand.  Newer captures already carry it.
        if not isinstance(item.get("reservation"), dict):
            item["reservation"] = reservation()
        return item

    def test_measured_pre_handoff_capture_is_clean(self) -> None:
        result = MODULE.evaluate_wireless_handoff(self.load("pre_handoff"))
        self.assertEqual(result["blockers"], [])
        self.assertTrue(result["evidence_complete"])
        self.assertFalse(result["launch_authorized"])

    def test_measured_post_handoff_capture_authorizes_launch(self) -> None:
        capture = self.load("post_handoff_pre_mu")
        result = MODULE.evaluate_installed_wireless_handoff(capture)
        self.assertEqual(result["blockers"], [])
        self.assertTrue(result["launch_authorized"])

    def test_measured_ttbr_decodes_to_the_derived_reservation(self) -> None:
        capture = self.load("post_handoff_pre_mu")
        self.assertEqual(
            MODULE._decode_ttbr_physical(capture["dart"]["sid1_ttbr"]),
            capture["reservation"]["base"],
        )

if __name__ == "__main__":
    unittest.main()
