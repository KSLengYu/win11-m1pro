# Aurora Silicon exact-ID USB BOT fallback

This package binds only `USB\VID_310E&PID_3930` to Windows' inbox
`USBSTOR_BULK` install sections. It contains no function-driver binary, filter,
protocol-compatible match, or private service. `USBSTOR.SYS`, its service
configuration, `DriverFlags=1`, and USB/USB3 boot promotion remain owned by
the matching Windows image's `usbstor.inf`.

The INF intentionally does **not** match `USB\Class_08&SubClass_06&Prot_50` and
does not rewrite `08/06/62` to `08/06/50`. An exact-device match changes only
Windows driver selection. It cannot turn a UAS-only bridge into a BOT bridge.

## Build and validate

Build an unsigned, test-signable candidate package:

```sh
tools/driver package usb-bot -- --out /tmp/aurora-usb-bot
```

That output is deliberately marked descriptor-gate-required. To create an
artifact eligible for a deployment experiment, provide raw USB descriptors:

```sh
tools/driver package usb-bot -- \
  --out /tmp/aurora-usb-bot \
  --deployment-ready \
  --device-descriptor /path/to/device-descriptor.bin \
  --configuration-descriptor /path/to/configuration-descriptor.bin
```

The device descriptor must be exactly 18 bytes for VID `310E`, PID `3930`.
The configuration capture must be exactly `wTotalLength` bytes. Its first
interface descriptor must be alternate zero `08/06/50` with exactly one
bulk-IN and one bulk-OUT endpoint. This mirrors the matching inbox USBSTOR
binary, which consumes the first interface descriptor and stops at the next
alternate. BOT only in a later alternate, UAS-only `08/06/62`, malformed
captures, wrong devices, and protocol-0x50 claims without a bulk pair fail
closed.

## Catalog and test signing

The candidate contains `AuroraUsbBot.inf` and `AuroraUsbBot.cdf`; the CDF hashes
only the INF. On an ARM64 Windows/WinPE signing environment:

```cmd
infverif.exe /w /v AuroraUsbBot.inf
makecat.exe -v AuroraUsbBot.cdf
signtool.exe sign /v /fd SHA256 /f OEM_Test_Cert_2017.pfx /p "" AuroraUsbBot.cat
signtool.exe verify /v /pa AuroraUsbBot.cat
```

Run host tests with:

```sh
drivers/AuroraUsbBot/tests/run-host-tests.sh
```

Deployment is intentionally outside this directory. Do not install the INF
until `DESCRIPTOR-GATE.json` exists for the physical bridge capture.
