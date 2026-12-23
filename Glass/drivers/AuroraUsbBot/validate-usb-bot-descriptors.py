#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Fail-closed gate for the Aurora Silicon exact-ID USB BOT fallback.

The fallback is valid only for the intended bridge and only when its real USB
configuration descriptor exposes a mass-storage/SCSI/Bulk-Only alternate with
both bulk directions.  A UAS-only 08/06/62 interface is explicitly rejected.
"""

from __future__ import annotations

import argparse
import json
import pathlib
import struct
import sys
from dataclasses import dataclass, field


EXPECTED_VENDOR_ID = 0x310E
EXPECTED_PRODUCT_ID = 0x3930
USB_DESCRIPTOR_TYPE_DEVICE = 0x01
USB_DESCRIPTOR_TYPE_CONFIGURATION = 0x02
USB_DESCRIPTOR_TYPE_INTERFACE = 0x04
USB_DESCRIPTOR_TYPE_ENDPOINT = 0x05
USB_CLASS_MASS_STORAGE = 0x08
USB_SUBCLASS_SCSI = 0x06
USB_PROTOCOL_BULK_ONLY = 0x50
USB_PROTOCOL_UAS = 0x62
USB_ENDPOINT_TRANSFER_TYPE_MASK = 0x03
USB_ENDPOINT_TRANSFER_TYPE_BULK = 0x02


class DescriptorError(ValueError):
    pass


@dataclass
class InterfaceAlternate:
    offset: int
    number: int
    alternate: int
    declared_endpoints: int
    interface_class: int
    interface_subclass: int
    interface_protocol: int
    endpoint_count: int = 0
    bulk_in: list[int] = field(default_factory=list)
    bulk_out: list[int] = field(default_factory=list)

    @property
    def is_bot(self) -> bool:
        return (
            self.interface_class == USB_CLASS_MASS_STORAGE
            and self.interface_subclass == USB_SUBCLASS_SCSI
            and self.interface_protocol == USB_PROTOCOL_BULK_ONLY
        )

    def as_dict(self) -> dict[str, object]:
        return {
            "offset": self.offset,
            "interface": self.number,
            "alternate": self.alternate,
            "class": self.interface_class,
            "subclass": self.interface_subclass,
            "protocol": self.interface_protocol,
            "declared_endpoints": self.declared_endpoints,
            "observed_endpoints": self.endpoint_count,
            "bulk_in": self.bulk_in,
            "bulk_out": self.bulk_out,
        }


def _read_exact(path: pathlib.Path) -> bytes:
    try:
        data = path.read_bytes()
    except OSError as error:
        raise DescriptorError(f"cannot read {path}: {error}") from error
    if not data:
        raise DescriptorError(f"descriptor is empty: {path}")
    return data


def parse_device_descriptor(data: bytes) -> dict[str, int]:
    if len(data) != 18:
        raise DescriptorError(
            f"device descriptor must be exactly 18 bytes, got {len(data)}"
        )
    if data[0] != 18 or data[1] != USB_DESCRIPTOR_TYPE_DEVICE:
        raise DescriptorError("input is not a complete USB device descriptor")
    vendor_id, product_id = struct.unpack_from("<HH", data, 8)
    if (vendor_id, product_id) != (EXPECTED_VENDOR_ID, EXPECTED_PRODUCT_ID):
        raise DescriptorError(
            "wrong USB device: "
            f"expected {EXPECTED_VENDOR_ID:04x}:{EXPECTED_PRODUCT_ID:04x}, "
            f"got {vendor_id:04x}:{product_id:04x}"
        )
    return {
        "vendor_id": vendor_id,
        "product_id": product_id,
        "device_release": struct.unpack_from("<H", data, 12)[0],
        "configuration_count": data[17],
    }


def parse_configuration_descriptor(data: bytes) -> tuple[dict[str, int], list[InterfaceAlternate]]:
    if len(data) < 9:
        raise DescriptorError("configuration descriptor is shorter than its header")
    if data[0] != 9 or data[1] != USB_DESCRIPTOR_TYPE_CONFIGURATION:
        raise DescriptorError("input does not begin with a USB configuration descriptor")
    total_length = struct.unpack_from("<H", data, 2)[0]
    if total_length != len(data):
        raise DescriptorError(
            "configuration capture must contain exactly wTotalLength bytes: "
            f"header says {total_length}, file has {len(data)}"
        )

    interfaces: list[InterfaceAlternate] = []
    current: InterfaceAlternate | None = None
    offset = 0
    while offset < total_length:
        if offset + 2 > total_length:
            raise DescriptorError(f"truncated descriptor header at offset {offset:#x}")
        length = data[offset]
        descriptor_type = data[offset + 1]
        if length < 2:
            raise DescriptorError(f"invalid bLength {length} at offset {offset:#x}")
        if offset + length > total_length:
            raise DescriptorError(f"descriptor overruns wTotalLength at offset {offset:#x}")

        if descriptor_type == USB_DESCRIPTOR_TYPE_INTERFACE:
            if length < 9:
                raise DescriptorError(f"short interface descriptor at offset {offset:#x}")
            current = InterfaceAlternate(
                offset=offset,
                number=data[offset + 2],
                alternate=data[offset + 3],
                declared_endpoints=data[offset + 4],
                interface_class=data[offset + 5],
                interface_subclass=data[offset + 6],
                interface_protocol=data[offset + 7],
            )
            interfaces.append(current)
        elif descriptor_type == USB_DESCRIPTOR_TYPE_ENDPOINT:
            if length < 7:
                raise DescriptorError(f"short endpoint descriptor at offset {offset:#x}")
            if current is None:
                raise DescriptorError(f"endpoint precedes any interface at offset {offset:#x}")
            current.endpoint_count += 1
            endpoint_address = data[offset + 2]
            attributes = data[offset + 3]
            if (
                attributes & USB_ENDPOINT_TRANSFER_TYPE_MASK
            ) == USB_ENDPOINT_TRANSFER_TYPE_BULK:
                if endpoint_address & 0x80:
                    current.bulk_in.append(endpoint_address)
                else:
                    current.bulk_out.append(endpoint_address)
        offset += length

    if not interfaces:
        raise DescriptorError("configuration contains no interface descriptors")
    for interface in interfaces:
        if interface.endpoint_count != interface.declared_endpoints:
            raise DescriptorError(
                "endpoint-count mismatch for interface "
                f"{interface.number} alternate {interface.alternate}: "
                f"declared {interface.declared_endpoints}, observed "
                f"{interface.endpoint_count}"
            )

    configuration = {
        "total_length": total_length,
        "interface_count": data[4],
        "configuration_value": data[5],
    }
    observed_interface_numbers = {interface.number for interface in interfaces}
    if len(observed_interface_numbers) != configuration["interface_count"]:
        raise DescriptorError(
            "bNumInterfaces mismatch: "
            f"declared {configuration['interface_count']}, observed "
            f"{len(observed_interface_numbers)}"
        )
    if configuration["configuration_value"] == 0:
        raise DescriptorError("bConfigurationValue zero is not selectable")
    return configuration, interfaces


def validate(device_data: bytes, configuration_data: bytes) -> dict[str, object]:
    device = parse_device_descriptor(device_data)
    configuration, interfaces = parse_configuration_descriptor(configuration_data)
    # This exact USBSTOR binary consumes the first interface descriptor and
    # stops parsing at the next interface/alternate.  Accepting BOT only in a
    # later alternate would approve a package that selects the wrong endpoint
    # layout, so the deployment gate intentionally models that behavior.
    first = interfaces[0]
    valid_bot = []
    if (
        first.is_bot
        and first.alternate == 0
        and first.declared_endpoints == 2
        and len(first.bulk_in) == 1
        and len(first.bulk_out) == 1
        and (first.bulk_in[0] & 0x0F) != 0
        and (first.bulk_out[0] & 0x0F) != 0
    ):
        valid_bot.append(first)
    if not valid_bot:
        storage = [
            interface
            for interface in interfaces
            if interface.interface_class == USB_CLASS_MASS_STORAGE
            and interface.interface_subclass == USB_SUBCLASS_SCSI
        ]
        protocols = sorted({interface.interface_protocol for interface in storage})
        suffix = ""
        if protocols == [USB_PROTOCOL_UAS]:
            suffix = "; device is UAS-only (08/06/62), so BOT binding would lie"
        raise DescriptorError(
            "first interface is not a selectable alt-0 08/06/50 interface "
            "with exactly one bulk IN and one bulk OUT endpoint"
            + suffix
        )
    return {
        "gate": "pass",
        "device": device,
        "configuration": configuration,
        "bot_alternates": [interface.as_dict() for interface in valid_bot],
        "all_interfaces": [interface.as_dict() for interface in interfaces],
    }


def main() -> int:
    parser = argparse.ArgumentParser(description=__doc__)
    parser.add_argument("--device", type=pathlib.Path, required=True)
    parser.add_argument("--configuration", type=pathlib.Path, required=True)
    parser.add_argument("--json", action="store_true")
    arguments = parser.parse_args()
    try:
        result = validate(
            _read_exact(arguments.device),
            _read_exact(arguments.configuration),
        )
    except DescriptorError as error:
        print(f"Aurora Silicon USB BOT descriptor gate: FAIL: {error}", file=sys.stderr)
        return 1
    if arguments.json:
        print(json.dumps(result, indent=2, sort_keys=True))
    else:
        alternate = result["bot_alternates"][0]
        print(
            "Aurora Silicon USB BOT descriptor gate: PASS "
            f"{EXPECTED_VENDOR_ID:04x}:{EXPECTED_PRODUCT_ID:04x} "
            f"interface={alternate['interface']} alternate={alternate['alternate']} "
            f"bulk-in={alternate['bulk_in']} bulk-out={alternate['bulk_out']}"
        )
    return 0


if __name__ == "__main__":
    raise SystemExit(main())
