#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Static fail-closed checks for the J414s AppleDart WDF boundary."""

from __future__ import annotations

from pathlib import Path
import unittest


REPO = Path(__file__).resolve().parents[1]


class AppleDartPlatformTests(unittest.TestCase):
    def test_inventory_stage_adopts_exact_read_only_t8110_handoff(self) -> None:
        header = (REPO / "drivers/AppleDart/AppleDart.h").read_text(
            encoding="utf-8"
        )
        source = (REPO / "drivers/AppleDart/AppleDart.c").read_text(
            encoding="utf-8"
        )

        self.assertIn("APPLE_DART_J414S_PCIE0_BASE 0x0000000594000000ULL", header)
        self.assertIn("APPLE_DART_J414S_PCIE0_LENGTH 0x00004000UL", header)
        self.assertIn("APPLE_DART_J414S_PT_CARVEOUT_LENGTH 0x00010000UL", header)
        # The page-table carveout base is m1n1-allocated and boot-dependent;
        # a fixed macro for it was the actual cause of wireless never coming
        # up (drivers/AppleDart/DART_HANDOFF.md). It must
        # never be reintroduced as a live #define, only referenced in the
        # historical-context comment explaining why it was removed.
        self.assertNotIn("#define APPLE_DART_J414S_PT_CARVEOUT_BASE", header)
        for line in header.splitlines():
            if "APPLE_DART_J414S_PT_CARVEOUT_BASE" in line:
                self.assertTrue(
                    line.lstrip().startswith("*"),
                    f"APPLE_DART_J414S_PT_CARVEOUT_BASE must only appear in "
                    f"a comment, found: {line!r}",
                )
        # DRT0 no longer publishes a _CRS for either range (see
        # test_discovers_both_ranges_from_drt0_acpi_methods), so the driver
        # must NOT demand two memory descriptors any more -- that demand is
        # precisely what made ACPI\NTAS0011 fail start with
        # STATUS_DEVICE_CONFIGURATION_ERROR and requirements=0. What it must
        # still refuse is a resource list that could only come from the old,
        # unarbitrable contract: more than one memory descriptor (the second
        # would be the reserved-DRAM carveout) or any interrupt.
        self.assertNotIn(
            "memoryResources != 2",
            source,
            "the two-descriptor _CRS contract was replaced by DRT0's "
            "integer methods and must not be reintroduced",
        )
        self.assertIn("memoryResources > 1", source)
        self.assertIn("interruptResources != 0", source)
        self.assertIn("&ntasi_dart_params_t8110", source)
        self.assertIn("context->InventoryReady = TRUE", source)
        self.assertIn("context->InheritedDomainReady = TRUE", source)
        self.assertIn("context->WirelessHandoffReady = TRUE", source)
        self.assertIn("ntasi_dart_t8110_domain_validate_inherited", source)
        self.assertIn("ntasi_dart_runtime_validate_inherited_deny_all", source)
        self.assertIn("ntasi_dart_wireless_handoff_validate", source)
        self.assertIn("context->PageTables", source)
        self.assertNotIn("STATUS_NOT_IMPLEMENTED", source)
        self.assertNotIn("ntasi_dart_t8110_domain_install", source)
        self.assertNotIn("context->Sart", source)

        # AppleDart.sys is now the DART *provider*, not an inventory-only
        # adopter, so it must be able to write the carveout's client L2 page
        # and the one L1 entry that points at it -- the write path the handoff
        # ABI explicitly reserves for Windows ("m1n1 never writes this page").
        # The mapping is therefore PAGE_READWRITE, and the old
        # "PAGE_READONLY / no PAGE_READWRITE / no WRITE_REGISTER_" assertions
        # can no longer hold.
        #
        # The guarantee is NARROWED rather than dropped, and the assertions
        # below are what pin the narrowing. They are strictly more specific
        # than the ones they replace: it is not enough that the driver writes
        # little, it must write exactly one register with exactly one value.
        self.assertIn("PAGE_READWRITE | PAGE_NOCACHE", source)
        self.assertIn("WHY THESE MAPPINGS ARE NOW WRITABLE", source)
        # Ordering: the provider is armed only AFTER every read-only
        # validation has passed against a still-pristine carveout.
        # Find the CALL, not the mention of the name in the header comment
        # above AppleDartMapResource.
        start_index = source.index("status = AppleDartClientServerStart(")
        for predicate in (
            "ntasi_dart_wireless_handoff_validate",
            "ntasi_dart_runtime_validate_inherited_deny_all",
            "ntasi_dart_t8110_domain_validate_inherited",
        ):
            self.assertLess(
                source.index(predicate),
                start_index,
                f"{predicate} must run before the provider is armed",
            )
        # ReleaseHardware must restore the pristine carveout, or a later
        # PrepareHardware would reject this driver's own leftovers as a
        # corrupted m1n1 handoff.
        self.assertIn("AppleDartClientServerStop", source)
        release_index = source.index("AppleDartEvtReleaseHardware(\n")
        self.assertLess(
            release_index,
            source.index("AppleDartClientServerStop", release_index),
            "ReleaseHardware must call AppleDartClientServerStop",
        )

        # The carveout is still discovered, never assumed: its base is
        # whatever RSVB reported this boot.
        self.assertIn("discovered page-table carveout", source)
        self.assertIn("AcpiPlan.reservation_base", source)

    def test_discovers_both_ranges_from_drt0_acpi_methods(self) -> None:
        """The firmware/driver half that was missing, pinned end to end.

        Mu's DRT0 publishes no _CRS for the DART aperture or the page-table
        carveout, because the carveout is loader-owned reserved DRAM that the
        root memory arbiter will never grant (measured: code 12, then
        problem=10/0xC0000182 once the _CRS was withdrawn and the driver was
        still looking for descriptors). Both ranges arrive as integer methods
        on DRT0 instead. This test pins that channel on the driver side so it
        cannot silently regress to resource-list matching.
        """
        header = (REPO / "drivers/AppleDart/AppleDart.h").read_text(
            encoding="utf-8"
        )
        source = (REPO / "drivers/AppleDart/AppleDart.c").read_text(
            encoding="utf-8"
        )
        core_header = (
            REPO / "drivers/AppleDart/AppleDartAcpiDiscoveryCore.h"
        ).read_text(encoding="utf-8")
        core = (
            REPO / "drivers/AppleDart/AppleDartAcpiDiscoveryCore.c"
        ).read_text(encoding="utf-8")

        # The six method names are the ABI. They must match
        # NtasiInstallWirelessDartTable() in
        # Silicon/Apple/AppleSiliconPkg/Drivers/AcpiPlatformDxe/
        # AcpiPlatform.c exactly.
        for method in ("DRTB", "DRTH", "DRTL", "RSVB", "RSVH", "RSVS"):
            self.assertIn(f'"{method}"', header, f"{method} must be named")
            self.assertIn(
                f"APPLE_DART_ACPI_METHOD_", header
            )

        # Evaluation goes to this device's own ACPI PDO over the *internal*
        # IOCTL, which is unreachable from user mode.
        self.assertIn("IOCTL_ACPI_EVAL_METHOD", source)
        self.assertIn("WdfIoTargetSendInternalIoctlSynchronously", source)
        self.assertIn("WdfDeviceGetIoTarget", source)
        self.assertNotIn("WdfIoTargetSendIoctlSynchronously(", source)
        # Bounded: a wedged ACPI path must fail device start, not hang it.
        self.assertIn("WDF_REQUEST_SEND_OPTION_TIMEOUT", source)

        # Both ranges are mapped from the method plan with MmMapIoSpaceEx, and
        # the addresses stay TRUE physical addresses.
        self.assertIn("MmMapIoSpaceEx", source)
        self.assertIn("AcpiPlan.dart_base", source)
        self.assertIn("AcpiPlan.reservation_base", source)

        # Nothing may be mapped before the plan has been validated.
        validate_index = source.index("ntasi_dart_acpi_plan_validate")
        map_index = source.index("AppleDartMapResource(&context->Dart")
        self.assertLess(
            validate_index,
            map_index,
            "the ACPI plan must be validated before any MmMapIoSpaceEx",
        )

        # The reply decode is anchored to the real WDK layout rather than to a
        # transcribed one -- this project has been bitten by hand-written
        # headers that disagreed with the originals.
        for anchored in (
            "FIELD_OFFSET(ACPI_EVAL_OUTPUT_BUFFER_V1, Argument)",
            "FIELD_OFFSET(ACPI_METHOD_ARGUMENT_V2, Data)",
            "ACPI_EVAL_OUTPUT_BUFFER_SIGNATURE_V2",
        ):
            self.assertIn(anchored, source)
            self.assertIn("_Static_assert", source)

        # 64-bit safety. Both values that matter are wider than 32 bits, so a
        # truncated method result must be impossible to map: the high-half
        # methods repair it, and a value below the 4-GiB floor is refused.
        self.assertIn("NTASI_DART_ACPI_MIN_PHYSICAL_BASE", core_header)
        self.assertIn("ntasi_dart_acpi_compose_u64", source)
        self.assertIn("ERR_RESERVATION_TRUNCATED", core)

        # The reservation is never compared against a constant -- that is the
        # entire point of the discovery ABI.
        self.assertNotIn("0x10022000000", core)
        self.assertNotIn("0x103FFFF0000", core)
        self.assertNotIn("0x103ffff0000", core)

        # Requirement: no failure reaches the log as a bare status code.
        # Every enum member must have its own sentence in the switch.
        for line in core_header.splitlines():
            stripped = line.strip()
            if stripped.startswith("NTASI_DART_ACPI_ERR_") and "=" in stripped:
                name = stripped.split("=")[0].strip()
                self.assertIn(
                    f"case {name}:",
                    core,
                    f"{name} must have its own explanatory message",
                )
        self.assertIn("ntasi_dart_acpi_status_text", source)

    def test_refuses_to_reintroduce_the_unarbitrable_carveout_resource(
        self,
    ) -> None:
        """The carveout must never be requested as a PnP resource again.

        MemoryInitPeiLib publishes the reservation as an
        EFI_RESOURCE_SYSTEM_MEMORY resource HOB and an EfiReservedMemoryType
        allocation HOB. Windows' root memory arbiter builds its assignable
        range list by subtracting exactly that class of range, so a device
        that asks for it is refused -- and a refused descriptor fails the
        whole devnode, with no partial grant and no fallback. This is a
        firmware-side property, but the driver records it so the reasoning
        survives with the code that depends on it.
        """
        source = (REPO / "drivers/AppleDart/AppleDart.c").read_text(
            encoding="utf-8"
        )
        self.assertIn("EfiReservedMemoryType", source)
        self.assertIn("root memory arbiter", source)
        # And it must not go looking for a second memory descriptor.
        self.assertNotIn("APPLE_DART_J414S_PT_CARVEOUT_LENGTH &&", source)

    def test_provider_writes_exactly_one_t8110_register(self) -> None:
        """The provider's single permitted MMIO write, pinned.

        AppleDart.sys may write TLB_CMD (0x80) with the SID-1 flush value and
        nothing else. TCR, TTBR, PROTECT and the stream enable/disable aliases
        must never be written, because the inherited domain is adopted rather
        than reinstalled.
        """
        server = (REPO / "drivers/AppleDart/AppleDartClientServer.c").read_text(
            encoding="utf-8"
        )
        # Exactly one gate function, and every write routes through it.
        self.assertIn("AppleDartClientWriteIsPermitted", server)
        self.assertIn(
            "return Offset == NTASI_DART_T8110_TLB_COMMAND_OFFSET &&", server
        )
        self.assertIn(
            "Value == NTASI_DART_T8110_TLB_COMMAND_FLUSH_SID1", server
        )
        # There is exactly one WRITE_REGISTER_ call in the whole provider.
        self.assertEqual(
            server.count("WRITE_REGISTER_"),
            1,
            "the provider must contain exactly one register write",
        )
        # And it must not touch any of the domain-installation registers.
        for forbidden in (
            "NTASI_DART_T8110_TCR_SID1_OFFSET",
            "NTASI_DART_T8110_TTBR_SID1_OFFSET",
            "NTASI_DART_T8110_PROTECT_OFFSET",
            "NTASI_DART_T8110_STREAM_ENABLE_OFFSET",
            "NTASI_DART_T8110_STREAM_DISABLE_OFFSET",
        ):
            self.assertNotIn(
                forbidden,
                server,
                f"the provider must never reference {forbidden}",
            )
        # The flush must be bounded, never an unbounded spin.
        self.assertIn("APPLE_DART_CLIENT_TLB_POLL_ATTEMPTS", server)
        self.assertIn("NTASI_DART_CLIENT_ERR_TLB_TIMEOUT", server)

    def test_provider_publishes_the_reconciled_client_interface(self) -> None:
        """One interface GUID, kernel-only transport, learned partitions.

        This is the deliverable that replaced two divergent, never-implemented
        designs, so the properties that made it a reconciliation are pinned
        rather than left to review.
        """
        abi = (
            REPO / "drivers/AppleBcmCommon/AppleDartClientAbi.h"
        ).read_text(encoding="utf-8")
        server = (REPO / "drivers/AppleDart/AppleDartClientServer.c").read_text(
            encoding="utf-8"
        )
        client = (
            REPO / "drivers/AppleBcmCommon/AppleBcmDartClient.c"
        ).read_text(encoding="utf-8")

        # A single GUID definition, used by provider and clients alike.
        self.assertIn("NTASI_DART_CLIENT_INTERFACE_GUID_INITIALIZER", abi)
        self.assertIn("NTASI_DART_CLIENT_INTERFACE_GUID_INITIALIZER", server)
        self.assertIn("NTASI_DART_CLIENT_INTERFACE_GUID_INITIALIZER", client)
        # It must NOT be the superseded Bluetooth-only proposal's GUID. The ABI
        # header does name it once, in prose, to record why it is deliberately
        # not reused -- so the assertion is that it never appears as code.
        for name, text in (("server", server), ("client", client)):
            self.assertNotIn(
                "c3a2e9f4",
                text.lower(),
                f"the superseded GUID must not appear in {name}",
            )
        for line in abi.splitlines():
            if "c3a2e9f4" in line.lower():
                self.assertTrue(
                    line.lstrip().startswith("*"),
                    f"the superseded GUID may only appear in a comment, "
                    f"found: {line!r}",
                )

        # Kernel-only transport: internal IOCTL on both ends, never public.
        self.assertIn("EvtIoInternalDeviceControl", server)
        self.assertIn("WdfIoTargetSendInternalIoctlSynchronously", client)
        # The public-IOCTL name appears once in prose, recording what the
        # superseded design used; it must never appear as a call.
        for line in client.splitlines():
            if "WdfIoTargetSendIoctlSynchronously" in line:
                self.assertTrue(
                    line.lstrip().startswith("*"),
                    f"the public IOCTL send may only appear in a comment, "
                    f"found: {line!r}",
                )

        # Clients learn their partition from ACQUIRE and validate against it,
        # rather than compiling in a partition constant.
        self.assertIn("ntasi_dart_client_validate_map_reply", client)
        self.assertIn("Client->PartitionBase", client)
        self.assertNotIn("APPLE_BCM_BT_DART_PARTITION_BASE", client)

        # MAP/UNMAP are atomic across the boundary: the four-phase lifecycle
        # stays internal to the provider.
        for phase in (
            "ntasi_dart_wireless_reserve",
            "ntasi_dart_wireless_publish_mapping",
            "ntasi_dart_wireless_begin_unmap",
            "ntasi_dart_wireless_complete_invalidation",
        ):
            self.assertIn(phase, server, f"{phase} must be driven by the provider")
            self.assertNotIn(
                phase, client, f"{phase} must not be exposed to clients"
            )
    def test_wdf_project_compiles_shared_wireless_ownership_core(self) -> None:
        project = (REPO / "drivers/AppleDart/AppleDart.vcxproj").read_text(
            encoding="utf-8"
        )
        self.assertIn('<ClCompile Include="AppleDartWirelessCore.c" />', project)
        self.assertIn('<ClInclude Include="AppleDartWirelessCore.h" />', project)
        self.assertIn(
            '<ClCompile Include="AppleDartT8110DomainCore.c" />', project
        )
        self.assertIn(
            '<ClInclude Include="AppleDartT8110DomainCore.h" />', project
        )
        self.assertIn(
            '<ClCompile Include="AppleDartWirelessHandoffCore.c" />', project
        )
        self.assertIn(
            '<ClInclude Include="AppleDartWirelessHandoffCore.h" />', project
        )
        self.assertNotIn('Include="AppleSartCore.c"', project)
        self.assertNotIn('Include="AppleSartRuntimeCore.c"', project)
        self.assertNotIn('Include="AppleSartCore.h"', project)
        self.assertNotIn('Include="AppleSartRuntimeCore.h"', project)


class AppleDartRequestRoutingTests(unittest.TestCase):
    """A queue with a callback on it receives NOTHING until it is a target.

    MEASURED, J414s, 2026-07-31.  AppleDartClientServer.c created its I/O
    queue with WDF_IO_QUEUE_CONFIG_INIT -- the non-default initialiser -- and
    nothing anywhere called WdfDeviceConfigureRequestDispatching.  A KMDF queue
    that is neither the device's default queue nor a configured dispatch target
    is fed only by WdfRequestForwardToIoQueue, and nothing forwards here, so
    FxPkgIo completed every IRP_MJ_INTERNAL_DEVICE_CONTROL with
    STATUS_INVALID_DEVICE_REQUEST (0xC0000010) BEFORE dispatch.  Consequences,
    all observed:

      * ACPI\\NTAS0011 reported ProblemCode 0, DevNodeStatus 0x0180000A -- a
        perfectly healthy devnode with a provider that could not serve one
        request.
      * AppleBcmWifi reached DART_CLIENT_ACQUIRED and failed with dart_status
        0xC0000010, terminal 0xC00000A3.
      * AppleBcmBluetooth uses the identical shared client path
        (AppleBcmDartClientOpen -> AppleBcmDartClientAcquire), so both radios
        were blocked by the same missing line.
      * The provider's own RejectCount stayed 0, because the in-handler
        control-code test was never reached.

    Nothing in the C compiler, in WDF, or in the devnode notices this.  These
    tests are the only place it is checked.
    """

    @classmethod
    def setUpClass(cls) -> None:
        cls.server = (
            REPO / "drivers/AppleDart/AppleDartClientServer.c"
        ).read_text(encoding="utf-8")
        cls.server_header = (
            REPO / "drivers/AppleDart/AppleDartClientServer.h"
        ).read_text(encoding="utf-8")

    @staticmethod
    def _code_lines(text: str) -> "list[str]":
        """Lines that are not obviously inside a block comment or a // note.

        The prose in this driver names both APIs on purpose, so a bare
        substring search would pass on a comment alone -- which is exactly the
        state that shipped.
        """
        lines = []
        in_block = False
        for raw in text.splitlines():
            line = raw.strip()
            if in_block:
                if "*/" in line:
                    in_block = False
                    line = line.split("*/", 1)[1].strip()
                else:
                    continue
            if "/*" in line and "*/" not in line:
                in_block = True
                line = line.split("/*", 1)[0].strip()
            elif "/*" in line:
                line = (line.split("/*", 1)[0] + line.split("*/", 1)[1]).strip()
            if line.startswith("*") or line.startswith("//"):
                continue
            if line:
                lines.append(line)
        return lines

    def test_internal_device_control_has_a_dispatch_target(self) -> None:
        """The property, stated once: something must ROUTE the request type.

        Two implementations satisfy it and the test accepts either, because
        what matters is the routing, not which API provides it:
          * WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE (the queue catches every
            request type WDF does not route elsewhere), or
          * WdfDeviceConfigureRequestDispatching(device, queue,
            WdfRequestTypeDeviceControlInternal) on a non-default queue.
        What is NOT accepted -- and is what shipped -- is a queue built with
        the plain initialiser and never named as a target.
        """
        code = self._code_lines(self.server)
        default_queue = [
            line for line in code
            if "WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(" in line
        ]
        configured = [
            line for line in code
            if "WdfDeviceConfigureRequestDispatching(" in line
        ]
        self.assertTrue(
            default_queue or configured,
            "the provider's queue is not a dispatch target for any request "
            "type: WDF will complete every IRP_MJ_INTERNAL_DEVICE_CONTROL "
            "with STATUS_INVALID_DEVICE_REQUEST before "
            "AppleDartClientEvtInternalIoctl can run",
        )
        if configured:
            call = self.server.index(
                "status = WdfDeviceConfigureRequestDispatching(")
            arguments = self.server[call:self.server.index(";", call)]
            self.assertIn(
                "WdfRequestTypeDeviceControlInternal",
                arguments,
                "the dispatch configuration must name the request type the "
                "clients actually send",
            )
            # The route and the callback must describe the SAME queue, or the
            # route points at a queue with no handler on it.
            self.assertIn("Server->Queue", arguments)
            self.assertLess(
                self.server.index("WdfIoQueueCreate("),
                call,
                "the queue must exist before it can be made a target",
            )
        else:
            self.assertNotIn(
                "WDF_IO_QUEUE_CONFIG_INIT(",
                "".join(code),
                "a default-queue driver must not also build the client queue "
                "with the non-default initialiser",
            )

    def test_the_handler_is_registered_on_the_routed_queue(self) -> None:
        """A route to a queue with no callback is the same dead end."""
        self.assertIn(
            "queueConfig.EvtIoInternalDeviceControl = "
            "AppleDartClientEvtInternalIoctl;",
            self.server,
        )

    def test_the_device_has_exactly_one_queue(self) -> None:
        """Which is why the routing decision is unambiguous.

        If a second queue ever appears, the choice between 'default queue' and
        'explicit dispatch target' stops being a formality and this test is
        the place that forces someone to make it again.
        """
        code = self._code_lines(self.server)
        creates = [line for line in code if "WdfIoQueueCreate(" in line]
        self.assertEqual(
            len(creates), 1,
            "a second queue changes what 'the default queue' means; re-derive "
            "the routing before adding one",
        )
        driver = (REPO / "drivers/AppleDart/AppleDart.c").read_text(
            encoding="utf-8"
        )
        self.assertNotIn(
            "WdfIoQueueCreate(", driver,
            "AppleDart.c dispatches PnP/power only; a queue there would "
            "compete for the same request types",
        )

    def test_the_routing_status_is_inspected_and_recorded(self) -> None:
        """WdfDeviceConfigureRequestDispatching is _Must_inspect_result_.

        More to the point: the defect this replaces was SILENT.  A fix that
        cannot fail loudly, or at least be read afterwards, would leave the
        next occurrence just as invisible.
        """
        if "WDF_IO_QUEUE_CONFIG_INIT_DEFAULT_QUEUE(" in self.server:
            self.skipTest("driver uses a default queue; there is no status to "
                          "record, which is the reason it was not chosen")
        self.assertIn("Server->InternalIoctlDispatchStatus = status;",
                      self.server)
        self.assertIn("Server->InternalIoctlDispatchConfigured", self.server)
        self.assertIn("BOOLEAN InternalIoctlDispatchConfigured;",
                      self.server_header)
        self.assertIn("NTSTATUS InternalIoctlDispatchStatus;",
                      self.server_header)
        # Logged at ERROR, because a provider with no route serves nobody.
        failure = self.server.index("WdfDeviceConfigureRequestDispatching(")
        window = self.server[failure:failure + 1200]
        self.assertIn("if (!NT_SUCCESS(status))", window)
        self.assertIn("DPFLTR_ERROR_LEVEL", window)

    def test_the_route_survives_a_provider_restart(self) -> None:
        """AppleDartClientServerStart() zeroes per-session state on every
        (re)start; the route is a device-configuration property set once in
        Create() and must not be inside anything that gets wiped."""
        create = self.server.index(
            "AppleDartClientServerCreate(PAPPLE_DART_CLIENT_SERVER Server,")
        start = self.server.index(
            "AppleDartClientServerStart(PAPPLE_DART_CLIENT_SERVER Server,")
        stop = self.server.index(
            "AppleDartClientServerStop(PAPPLE_DART_CLIENT_SERVER Server)")
        self.assertLess(create, start)
        self.assertIn(
            "Server->InternalIoctlDispatchConfigured =",
            self.server[create:start],
            "the route must be configured in Create(), which runs once per "
            "device, not in Start(), which re-runs on every D-cycle",
        )
        for name, body in (("Start", self.server[start:stop]),
                           ("Stop", self.server[stop:])):
            self.assertNotIn(
                "InternalIoctlDispatch", body,
                f"{name}() must not touch the route: it is a property of the "
                f"device's WDF configuration, not of the hardware session, "
                f"and clearing it would erase the evidence it exists to carry",
            )


if __name__ == "__main__":
    unittest.main()
