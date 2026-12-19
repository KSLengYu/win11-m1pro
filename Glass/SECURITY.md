# Security Policy

## Scope

Glass contains Windows ARM64 kernel-mode drivers (`drivers/`, including the Borealis GPU WDDM driver `AppleAgxWddm`), the Apple Interrupt Controller HAL extension (`drivers/AicHal/`), Borealis user-mode graphics and media libraries (`umd/`, `gpu/`), and firmware-staging tooling (`tools/`). Because kernel-mode drivers run at ring 0 (EL1) with direct MMIO, DMA/DART, and WDDM/MCDM privileges, security vulnerabilities in these components can lead to local privilege escalation, kernel memory corruption, or system instability.

## Reporting a Vulnerability

Please **do not** report security vulnerabilities through public GitHub issues or pull requests.

Instead, report vulnerabilities privately using **GitHub Security Advisories** on the `aurora-silicon/Glass` repository ("Security" → "Report a vulnerability").

When reporting, please include as much of the following as possible:

- Affected driver, component, or tool (file paths and commit/version).
- Target Apple Silicon model (`j813`, `j516c`, `j414s`, `j714s`, `j804`, etc.) and Windows 11 ARM64 build.
- Minimal reproduction steps or proof-of-concept input (for example, malformed IOCTL/D3DKMT escape buffer, malformed firmware/calibration file, or AppContainer sandbox escape).
- Impact assessment (crash/bugcheck, arbitrary kernel read/write, DMA isolation bypass, privilege escalation).

## Response Process

- We aim to acknowledge new private advisories within **5 business days**.
- Confirmed vulnerabilities will be prioritized according to severity (arbitrary kernel R/W, AppContainer escape, and DMA/UAT isolation breaks are treated as critical).
- Fixes will be developed privately and published alongside a coordinated advisory and release note once verified.

## Security Boundaries & Supported Configurations

- **Test Signing**: Glass drivers are currently development/test-signed (`bcdedit /set testsigning on`). Do not deploy test-signed builds on systems requiring production Secure Boot or WHQL code-integrity guarantees.
- **User-supplied firmware**: `tools/stage-aurora-vendorfw.ps1` verifies SHA-256 digests from the installer manifest before staging external firmware into `C:\Windows\System32\drivers\aurora-firmware\`. Drivers must treat all external firmware and calibration files as untrusted inputs and validate bounds and headers before DMA or MMIO programming.
- **No secrets or proprietary binaries**: Never attach proprietary Apple firmware dumps, macOS binaries, Wi-Fi credentials, or machine serial numbers to public issues or pull requests.
