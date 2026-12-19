# SPDX-License-Identifier: MIT
"""AppleBcmBluetooth must leave evidence that it ran, before it can fail.

MEASURED 2026-08-01. The Bluetooth devnode showed a yellow bang and
C:\\NTASI\\diag.cmd found NO StartTelemetry value under any key -- not a failure
status, no record at all -- while AppleBcmWifi and AppleDart both published
theirs on the same boot. That absence is unreadable, because AppleBcmBluetooth
first writes StartTelemetry inside AppleBcmBtPrepareHardwarePhysical, and three
completely different histories produce exactly the same nothing:

  1. the INF never bound and AppleBcmBluetooth.sys never loaded;
  2. it loaded, but PnP never handed it a devnode;
  3. EvtDeviceAdd ran and failed, so EvtDevicePrepareHardware never ran.

Those have three different repairs -- (1) is an INF/driver-store question,
(2) is a PCI function-1 enumeration question that has nothing to do with this
driver, (3) is a bug here. AppleBcmWifi closed the same gap on 2026-07-31 with
a REG_DWORD breadcrumb written through WdfDriverOpenParametersRegistryKey,
which needs only a WDFDRIVER and therefore works when no WDFDEVICE exists yet.
Bluetooth was left without one; these tests stop that asymmetry coming back.

They are structural on purpose. The regression guarded against is a refactor
that removes a breadcrumb or adds an early return that skips one, and no
behavioural host test can observe a registry write that a kernel driver makes.
"""

import re
import unittest
from pathlib import Path

ROOT = Path(__file__).resolve().parent.parent
BT_C = ROOT / "drivers" / "AppleBcmBluetooth" / "AppleBcmBluetooth.c"
BT_TELEMETRY_H = (
    ROOT / "drivers" / "AppleBcmBluetooth" / "AppleBcmBluetoothTelemetry.h"
)
WIFI_C = ROOT / "drivers" / "AppleBcmWifi" / "AppleBcmWifi.c"

RECORDER = "AppleBcmBtRecordAddDeviceStep"

#: The names an operator types into stock reg.exe. Renaming one silently
#: breaks every runbook and every past capture, so they are pinned here.
VALUE_NAMES = (
    "AppleBcmBluetoothAddDeviceStep",
    "AppleBcmBluetoothAddDeviceStatus",
    "AppleBcmBluetoothAddDeviceCount",
)


def strip_comments(text: str) -> str:
    text = re.sub(r"/\*.*?\*/", "", text, flags=re.DOTALL)
    return re.sub(r"//[^\n]*", "", text)


def function_body(source: str, name: str) -> str:
    """Brace-balanced body of the DEFINITION of `name` (not a call or decl)."""
    for match in re.finditer(r"\b" + re.escape(name) + r"\s*\(", source):
        cursor = source.find("(", match.end() - 1)
        depth = 0
        for index in range(cursor, len(source)):
            if source[index] == "(":
                depth += 1
            elif source[index] == ")":
                depth -= 1
                if depth == 0:
                    cursor = index + 1
                    break
        tail = source[cursor:cursor + 200].lstrip()
        if not tail.startswith("{"):
            continue
        start = source.index("{", cursor)
        depth = 0
        for index in range(start, len(source)):
            if source[index] == "{":
                depth += 1
            elif source[index] == "}":
                depth -= 1
                if depth == 0:
                    return source[start:index + 1]
    raise AssertionError(f"no definition of {name} found")


class BluetoothStartEvidenceTests(unittest.TestCase):
    def setUp(self) -> None:
        self.raw = BT_C.read_text()
        self.code = strip_comments(self.raw)

    def test_the_step_enum_is_declared_in_the_telemetry_header(self) -> None:
        """Offline readers decode it from the header, not from the .c."""
        header = BT_TELEMETRY_H.read_text()
        self.assertIn("enum APPLE_BCM_BT_ADD_DEVICE_STEP", header)
        # The two values that carry the whole diagnosis must keep their
        # numbering: 1 means "the image ran", 2 means "a devnode arrived".
        self.assertRegex(header, r"AppleBcmBtAddStepDriverEntry\s*=\s*1\b")
        self.assertRegex(header, r"AppleBcmBtAddStepEntered\s*=\s*2\b")

    def test_the_breadcrumb_does_not_need_a_wdfdevice(self) -> None:
        body = function_body(self.code, RECORDER)
        self.assertIn("WdfDriverOpenParametersRegistryKey", body)
        self.assertNotIn(
            "WdfDeviceOpenRegistryKey",
            body,
            "the breadcrumb must be writable when no WDFDEVICE exists yet; "
            "WdfDeviceOpenRegistryKey needs one and defeats the purpose",
        )

    def test_the_value_names_are_the_documented_ones(self) -> None:
        body = function_body(self.code, RECORDER)
        for name in VALUE_NAMES:
            self.assertIn(f'L"{name}"', body, f"{name} is not written")

    def test_a_failed_write_never_fails_the_driver(self) -> None:
        """Diagnostics must not be able to stop the driver from starting."""
        body = function_body(self.code, RECORDER)
        self.assertNotRegex(
            body,
            r"return\s+(?!;)",
            "the recorder must return void on every path -- a diagnostic "
            "write that could propagate a status would become a start failure",
        )

    def test_driver_entry_records_that_the_image_ran(self) -> None:
        body = function_body(self.code, "DriverEntry")
        self.assertIn("AppleBcmBtAddStepDriverEntry", body)
        # WdfGetDriver() is only valid after WdfDriverCreate succeeds, so the
        # record must come after the call -- but it must still be reached on
        # the success path, which is the whole point.
        create = body.index("WdfDriverCreate")
        record = body.index("AppleBcmBtAddStepDriverEntry")
        self.assertLess(create, record,
                        "WdfGetDriver() is invalid before WdfDriverCreate")

    def test_device_add_records_entry_before_anything_can_fail(self) -> None:
        body = function_body(self.code, "AppleBcmBtEvtDeviceAdd")
        self.assertIn("AppleBcmBtAddStepEntered", body)
        entered = body.index("AppleBcmBtAddStepEntered")
        for later in ("WdfDeviceCreate", "WdfIoQueueCreate",
                      "AppleBcmRingInitialize", "WdfSpinLockCreate"):
            self.assertLess(
                entered, body.index(later),
                f"{later} can fail, so the ENTERED breadcrumb must precede it",
            )

    def test_the_devnode_count_is_incremented_before_it_is_recorded(self) -> None:
        """A present DriverEntry step with count 0 is the "no devnode" case."""
        body = function_body(self.code, "AppleBcmBtEvtDeviceAdd")
        self.assertIn("InterlockedIncrement(&AppleBcmBtAddDeviceCount)", body)
        self.assertLess(
            body.index("InterlockedIncrement"),
            body.index("AppleBcmBtAddStepEntered"),
            "the count must be incremented before the record that carries it",
        )

    def test_every_exit_from_device_add_leaves_a_breadcrumb(self) -> None:
        """Otherwise one failing call is indistinguishable from never running."""
        body = function_body(self.code, "AppleBcmBtEvtDeviceAdd")
        returns = [m.start() for m in re.finditer(r"\breturn\b", body)]
        self.assertTrue(returns, "EvtDeviceAdd must return somewhere")
        for position in returns:
            window = body[max(0, position - 400):position]
            self.assertIn(
                RECORDER, window,
                "this return from EvtDeviceAdd is not preceded by a "
                f"breadcrumb: ...{body[max(0, position - 160):position + 40]!r}",
            )

    def test_success_is_distinguishable_from_the_last_failure(self) -> None:
        body = function_body(self.code, "AppleBcmBtEvtDeviceAdd")
        self.assertIn("AppleBcmBtAddStepComplete", body)
        self.assertIn("AppleBcmBtAddStepInterruptLock", body)

    def test_wifi_keeps_the_mechanism_this_one_is_modelled_on(self) -> None:
        """Parity check: if WiFi loses its breadcrumb, this asymmetry returns."""
        wifi = strip_comments(WIFI_C.read_text())
        self.assertIn("WdfDriverOpenParametersRegistryKey", wifi)
        self.assertIn("AppleBcmWifiRecordAddDeviceStep", wifi)


if __name__ == "__main__":
    unittest.main()
