# SPDX-License-Identifier: MIT
$ErrorActionPreference='Stop';$ProgressPreference='SilentlyContinue'
try {
 . ($PSScriptRoot+'\display-timeouts-v7.ps1')
 Restore-DisplayTimeouts | ConvertTo-Json -Compress -Depth 5
} catch { @{ok=$false;error=$_.Exception.Message}|ConvertTo-Json -Compress;exit 1 }
