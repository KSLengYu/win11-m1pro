#!/usr/bin/env python3
# Copyright (c) 2026 KSLengYu
# SPDX-License-Identifier: MIT
"""One-shot LAN HTTP bootstrap server to install Win32-OpenSSH ARM64 on Windows."""
from __future__ import annotations

import argparse
from http.server import BaseHTTPRequestHandler, HTTPServer
from pathlib import Path
import threading
import time

PS_TEMPLATE = r"""$ErrorActionPreference = 'Continue'
$ProgressPreference = 'SilentlyContinue'
$sb = New-Object System.Text.StringBuilder
function Log($msg) {
    Write-Host $msg
    [void]$sb.AppendLine($msg)
}

Log "=== Aurora M1 Pro Windows Win32-OpenSSH ARM64 Bootstrap ==="
$id = [Security.Principal.WindowsIdentity]::GetCurrent()
$principal = New-Object Security.Principal.WindowsPrincipal($id)
$isAdmin = $principal.IsInRole([Security.Principal.WindowsBuiltInRole]::Administrator)
Log ("USER=" + $env:USERNAME + " COMPUTER=" + $env:COMPUTERNAME + " ADMIN=" + $isAdmin)
if (-not $isAdmin) {
    Log "ERROR: Please run in Administrator Terminal (PowerShell)!"
}

$sshd = Get-Service -Name sshd -ErrorAction SilentlyContinue
if (-not $sshd) {
    Log "Downloading OpenSSH-ARM64.zip from __HOST_PORT__..."
    try {
        New-Item -ItemType Directory -Path "C:\Aurora" -Force | Out-Null
        $zip = "C:\Aurora\OpenSSH-ARM64.zip"
        Invoke-WebRequest -UseBasicParsing -Uri "http://__HOST_PORT__/openssh-arm64.zip" -OutFile $zip -TimeoutSec 60
        Log ("Downloaded: " + (Get-Item $zip).Length + " bytes")
        Log "Extracting to C:\Program Files\OpenSSH-ARM64 ..."
        Expand-Archive -Path $zip -DestinationPath "C:\Program Files" -Force
        $installer = "C:\Program Files\OpenSSH-ARM64\install-sshd.ps1"
        if (-not (Test-Path $installer)) {
            throw "install-sshd.ps1 not found at $installer"
        }
        Log "Running install-sshd.ps1 ..."
        $instOut = powershell.exe -NoProfile -ExecutionPolicy Bypass -File $installer 2>&1
        Log ("install-sshd: " + ($instOut -join " | "))
    } catch {
        Log ("Win32-OpenSSH install ERROR: " + $_.Exception.Message)
    }
    $sshd = Get-Service -Name sshd -ErrorAction SilentlyContinue
} else {
    Log ("sshd service already present: " + $sshd.Status)
}

$pub = "__PUBKEY__"
if ($sshd) {
    try {
        Set-Service -Name sshd -StartupType Automatic
        if ($sshd.Status -ne 'Running') {
            Start-Service sshd
        }
        $sshDir = "C:\ProgramData\ssh"
        if (-not (Test-Path $sshDir)) {
            New-Item -ItemType Directory -Path $sshDir -Force | Out-Null
        }
        $utf8NoBom = New-Object System.Text.UTF8Encoding($false)
        $adminKeys = Join-Path $sshDir "administrators_authorized_keys"
        [System.IO.File]::WriteAllText($adminKeys, $pub + "`n", $utf8NoBom)
        $icaclsOut = icacls.exe $adminKeys /inheritance:r /grant "*S-1-5-18:(F)" /grant "*S-1-5-32-544:(F)" 2>&1
        Log ("icacls admin_keys: " + ($icaclsOut -join " | "))

        $userSshDir = Join-Path $env:USERPROFILE ".ssh"
        if (-not (Test-Path $userSshDir)) {
            New-Item -ItemType Directory -Path $userSshDir -Force | Out-Null
        }
        $userKeys = Join-Path $userSshDir "authorized_keys"
        [System.IO.File]::WriteAllText($userKeys, $pub + "`n", $utf8NoBom)

        $fw = Get-NetFirewallRule -Name "OpenSSH-Server-In-TCP" -ErrorAction SilentlyContinue
        if (-not $fw) {
            New-NetFirewallRule -Name "OpenSSH-Server-In-TCP" -DisplayName "OpenSSH Server (sshd)" -Enabled True -Direction Inbound -Protocol TCP -Action Allow -LocalPort 22 | Out-Null
            Log "Firewall rule OpenSSH-Server-In-TCP created"
        } else {
            Enable-NetFirewallRule -Name "OpenSSH-Server-In-TCP" | Out-Null
            Log "Firewall rule OpenSSH-Server-In-TCP enabled"
        }

        Restart-Service sshd
        Log ("sshd restarted: " + (Get-Service sshd).Status)
    } catch {
        Log ("OpenSSH configure ERROR: " + $_.Exception.Message)
    }
} else {
    Log "ERROR: sshd service still missing after install attempt"
}

Log ""
Log "=== AppleDisplay (idempotent) ==="
try {
    $vol = Get-Volume -FileSystemLabel WINSRC -ErrorAction SilentlyContinue | Select-Object -First 1
    if ($vol -and $vol.DriveLetter) {
        $inf = "$($vol.DriveLetter):\aurora\drivers\post-boot\AppleDisplay\AppleDisplay.inf"
        if (Test-Path $inf) {
            $out = pnputil.exe /add-driver $inf /install 2>&1
            Log ($out -join "`n")
        } else {
            Log ("SKIP: not found " + $inf)
        }
    } else {
        Log "SKIP: WINSRC volume not found"
    }
} catch {
    Log ("AppleDisplay ERROR: " + $_.Exception.Message)
}

Log ""
Log "=== IPv4 Addresses ==="
Get-NetIPAddress -AddressFamily IPv4 -ErrorAction SilentlyContinue |
    Where-Object { $_.IPAddress -ne '127.0.0.1' -and $_.IPAddress -notlike '169.254.*' } |
    ForEach-Object { Log ($_.InterfaceAlias + " : " + $_.IPAddress + "/" + $_.PrefixLength) }

Log ""
Log "=== sshd & Port 22 ==="
$s = Get-Service sshd -ErrorAction SilentlyContinue
if ($s) { Log ("Service sshd: " + $s.Status + " (" + $s.StartType + ")") } else { Log "Service sshd: MISSING" }
Get-NetTCPConnection -LocalPort 22 -State Listen -ErrorAction SilentlyContinue |
    ForEach-Object { Log ("LISTEN " + $_.LocalAddress + ":" + $_.LocalPort) }

Log ""
Log "=== pnputil Net ==="
Log ((pnputil.exe /enum-devices /class Net 2>&1) -join "`n")

Log ""
Log "=== pnputil Problem ==="
Log ((pnputil.exe /enum-devices /problem 2>&1) -join "`n")

Log ""
Log "=== pnputil ACPI\NTAS0070\0 ==="
Log ((pnputil.exe /enum-devices /instanceid "ACPI\NTAS0070\0" 2>&1) -join "`n")

Log ""
Log "=== Minidump ==="
if (Test-Path "C:\Windows\Minidump") {
    $dumps = Get-ChildItem "C:\Windows\Minidump" -ErrorAction SilentlyContinue
    if ($dumps) {
        $dumps | ForEach-Object { Log ($_.Name + " " + $_.Length + " " + $_.LastWriteTime) }
    } else {
        Log "(empty)"
    }
} else {
    Log "(none)"
}

$report = $sb.ToString()
try {
    Invoke-RestMethod -Uri "http://__HOST_PORT__/report" -Method Post -Body ([System.Text.Encoding]::UTF8.GetBytes($report)) -ContentType "text/plain; charset=utf-8" -TimeoutSec 15 | Out-Null
    Write-Host ""
    Write-Host "[OK] Report sent to __HOST_PORT__! You can close this window later." -ForegroundColor Green
} catch {
    Write-Host ("[WARN] Failed to POST report: " + $_.Exception.Message) -ForegroundColor Yellow
}
"""


def build_ps_bytes(host_ip: str, port: int, pubkey: str) -> bytes:
    host_port = f"{host_ip}:{port}"
    ps_script = PS_TEMPLATE.replace("__HOST_PORT__", host_port).replace("__PUBKEY__", pubkey)
    if not all(ord(c) < 128 for c in ps_script):
        raise ValueError("Generated PowerShell script must be pure ASCII")
    return ps_script.encode("ascii")


def make_handler(zip_path: Path, report_path: Path, ps_bytes: bytes):
    class Handler(BaseHTTPRequestHandler):
        def log_message(self, fmt, *args):
            print(f"[bootstrap] {self.address_string()} - {fmt % args}", flush=True)

        def _send_zip(self, head_only: bool = False):
            if not zip_path.is_file():
                self.send_response(404)
                self.end_headers()
                return
            data = zip_path.read_bytes()
            self.send_response(200)
            self.send_header("Content-Type", "application/zip")
            self.send_header("Content-Length", str(len(data)))
            self.end_headers()
            if not head_only:
                self.wfile.write(data)

        def do_HEAD(self):
            if self.path == "/openssh-arm64.zip":
                self._send_zip(head_only=True)
            elif self.path in ("/s", "/setup-ssh.ps1"):
                self.send_response(200)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(ps_bytes)))
                self.end_headers()
            else:
                self.send_response(404)
                self.end_headers()

        def do_GET(self):
            if self.path in ("/s", "/setup-ssh.ps1"):
                self.send_response(200)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(ps_bytes)))
                self.end_headers()
                self.wfile.write(ps_bytes)
            elif self.path == "/openssh-arm64.zip":
                self._send_zip(head_only=False)
            else:
                self.send_response(404)
                self.end_headers()

        def do_POST(self):
            if self.path == "/report":
                length = int(self.headers.get("Content-Length", "0"))
                body = self.rfile.read(length).decode("utf-8", errors="replace")
                report_path.parent.mkdir(parents=True, exist_ok=True)
                report_path.write_text(body, encoding="utf-8")
                print("\n===== WINDOWS BOOTSTRAP REPORT =====", flush=True)
                print(body, flush=True)
                print("===== END REPORT =====\n", flush=True)
                resp = b"OK\n"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain; charset=utf-8")
                self.send_header("Content-Length", str(len(resp)))
                self.end_headers()
                self.wfile.write(resp)

                def _stop():
                    time.sleep(1.0)
                    self.server.shutdown()

                threading.Thread(target=_stop, daemon=True).start()
            else:
                self.send_response(404)
                self.end_headers()

    return Handler


def parse_args() -> argparse.Namespace:
    parser = argparse.ArgumentParser(
        description="Serve a one-shot PowerShell script and OpenSSH-ARM64.zip over LAN HTTP."
    )
    parser.add_argument("--bind", default="0.0.0.0", help="Bind address (default: 0.0.0.0)")
    parser.add_argument("--host-ip", required=True, help="Reachable LAN IPv4 address of this host")
    parser.add_argument("--port", type=int, default=8766, help="HTTP port (default: 8766)")
    parser.add_argument("--zip", dest="zip_path", required=True, type=Path, help="Path to OpenSSH-ARM64.zip")
    key_group = parser.add_mutually_exclusive_group(required=True)
    key_group.add_argument("--pubkey", help="SSH public key string to authorize")
    key_group.add_argument("--pubkey-file", type=Path, help="File containing the SSH public key")
    parser.add_argument(
        "--report",
        dest="report_path",
        type=Path,
        default=Path("win-ssh-bootstrap-report.txt"),
        help="Output path for the POSTed report (default: win-ssh-bootstrap-report.txt)",
    )
    return parser.parse_args()


def main():
    args = parse_args()
    pubkey = (
        args.pubkey_file.read_text(encoding="utf-8").strip()
        if args.pubkey_file is not None
        else args.pubkey.strip()
    )
    if not pubkey or "\n" in pubkey or "\r" in pubkey:
        raise SystemExit("SSH public key must be a single non-empty line")
    if not args.zip_path.is_file():
        raise SystemExit(f"Missing OpenSSH zip: {args.zip_path}")

    ps_bytes = build_ps_bytes(args.host_ip, args.port, pubkey)
    handler = make_handler(args.zip_path, args.report_path, ps_bytes)
    server = HTTPServer((args.bind, args.port), handler)
    print(
        f"[bootstrap] Listening on http://{args.bind}:{args.port}/s "
        f"(advertising {args.host_ip}:{args.port}, zip={args.zip_path.name}, POST /report -> {args.report_path})",
        flush=True,
    )
    server.serve_forever()
    server.server_close()
    print("[bootstrap] Server stopped cleanly.", flush=True)


if __name__ == "__main__":
    main()
