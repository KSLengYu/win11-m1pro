# SPDX-License-Identifier: MIT
# Aurora Silicon serial agent supervisor.
#
# Keeps the agent alive across crashes, self-updates and requested restarts, so
# the host<->guest channel survives me pushing a bad agent -- which is the whole
# risk of letting the far end rewrite itself over a wire I cannot reach any
# other way.
#
# Exit-code contract with the agent:
#   0   clean restart requested (EXIT verb, or after UPDATE swapped the file)
#   99  stop supervising and quit (STOP verb) -- the ONLY way to end this loop
#   *   crash / unexpected exit -> restart with backoff
#
# ROLLBACK: an agent that survives $PROMOTE_AFTER seconds is copied to
# agent.last-good.ps1. If $MAX_FAST_FAILS consecutive starts die faster than
# that, the last-good copy is restored over the current one. So the worst case
# for a broken push is a short outage, not a dead channel and a trip to fetch
# the SSD.

$ErrorActionPreference = 'Continue'
$ROOT          = 'C:\AuroraSilicon\serial'
$AGENT         = Join-Path $ROOT 'aurora-agent.ps1'
$LASTGOOD      = Join-Path $ROOT 'aurora-agent.last-good.ps1'
$LOG           = Join-Path $ROOT 'supervisor.log'
$PROMOTE_AFTER = 45      # seconds alive before an agent is trusted
$MAX_FAST_FAILS= 3
$BACKOFF_MAX   = 30

if (-not (Test-Path $ROOT)) { New-Item -ItemType Directory -Path $ROOT -Force | Out-Null }

function Write-Log([string]$m) {
    $line = "{0} {1}" -f (Get-Date -Format 'yyyy-MM-dd HH:mm:ss'), $m
    Write-Host $line
    try { Add-Content -LiteralPath $LOG -Value $line -ErrorAction SilentlyContinue } catch { }
    # keep the log from growing without bound on a machine that may run for days
    try {
        $f = Get-Item -LiteralPath $LOG -ErrorAction SilentlyContinue
        if ($f -and $f.Length -gt 1MB) {
            $keep = Get-Content -LiteralPath $LOG -Tail 200
            Set-Content -LiteralPath $LOG -Value $keep
        }
    } catch { }
}

Write-Log "supervisor starting; agent=$AGENT"
$fastFails = 0
$backoff = 1

while ($true) {
    if (-not (Test-Path -LiteralPath $AGENT)) {
        if (Test-Path -LiteralPath $LASTGOOD) {
            Write-Log "agent missing; restoring last-good"
            Copy-Item -LiteralPath $LASTGOOD -Destination $AGENT -Force
        } else {
            Write-Log "agent missing and no last-good; waiting"
            Start-Sleep -Seconds 10
            continue
        }
    }

    $started = Get-Date
    $launchedHash = $null
    try { $launchedHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $AGENT).Hash } catch { }
    Write-Log "starting agent"
    $code = 1
    try {
        $p = Start-Process -FilePath 'powershell.exe' `
             -ArgumentList @('-NoProfile','-ExecutionPolicy','Bypass','-File',$AGENT) `
             -NoNewWindow -PassThru -Wait
        $code = $p.ExitCode
    } catch {
        Write-Log ("failed to launch agent: " + $_.Exception.Message)
        $code = -1
    }
    $alive = [int]((Get-Date) - $started).TotalSeconds
    Write-Log "agent exited code=$code after ${alive}s"

    if ($code -eq 99) { Write-Log "STOP requested; supervisor exiting"; break }

    if ($alive -ge $PROMOTE_AFTER) {
        $fastFails = 0
        $backoff = 1
        try {
            $currentHash = (Get-FileHash -Algorithm SHA256 -LiteralPath $AGENT).Hash
            if ($launchedHash -and $currentHash -eq $launchedHash) {
                Copy-Item -LiteralPath $AGENT -Destination $LASTGOOD -Force
                Write-Log "promoted current agent to last-good"
            } else {
                Write-Log "agent changed while the prior process ran; not promoting an unproven file"
            }
        } catch { Write-Log ("promote failed: " + $_.Exception.Message) }
    } else {
        $fastFails++
        Write-Log "fast failure $fastFails/$MAX_FAST_FAILS"
        if ($fastFails -ge $MAX_FAST_FAILS -and (Test-Path -LiteralPath $LASTGOOD)) {
            Write-Log "ROLLING BACK to last-good agent"
            Copy-Item -LiteralPath $LASTGOOD -Destination $AGENT -Force
            $fastFails = 0
        }
        Start-Sleep -Seconds $backoff
        $backoff = [Math]::Min($BACKOFF_MAX, $backoff * 2)
    }
}
Write-Log "supervisor stopped"
