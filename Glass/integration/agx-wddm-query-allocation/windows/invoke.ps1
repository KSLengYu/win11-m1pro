# SPDX-License-Identifier: MIT
[CmdletBinding()]
param([switch]$Execute,[string]$Luid,[string]$RunId,[string]$RunDir,[string]$ExpectedKmdSha256)
$ErrorActionPreference='Stop'
Set-StrictMode -Version Latest
if(-not $Execute){
 [ordered]@{mode='plan';hardware_accessed=$false;process_timeout_ms=30000;requires=@('verified activated candidate boot','explicit adapter LUID','unique run ID and fresh run directory','reviewed installed driver SHA256');qualification='raw D3DKMT allocation metadata only'}|ConvertTo-Json -Depth 4
 return
}
if($Luid -cnotmatch '^[0-9a-fA-F]{8}:[0-9a-fA-F]{8}$' -or $RunId -cnotmatch '^[a-zA-Z0-9_-]{1,64}$' -or $ExpectedKmdSha256 -cnotmatch '^[0-9a-fA-F]{64}$'){throw 'invalid explicit bindings'}
if(-not [IO.Path]::IsPathRooted($RunDir) -or (Test-Path -LiteralPath $RunDir)){throw 'run directory must be absolute and fresh'}
$Luid=$Luid.ToLowerInvariant();$ExpectedKmdSha256=$ExpectedKmdSha256.ToLowerInvariant()
$manifestPath=Join-Path $PSScriptRoot 'package-manifest.json';$exe=Join-Path $PSScriptRoot 'op4-probe-arm64.exe'
function Hash([string]$path){(Get-FileHash -LiteralPath $path -Algorithm SHA256).Hash.ToLowerInvariant()}
function WriteNew([string]$path,[string]$value){
 $bytes=[Text.UTF8Encoding]::new($false).GetBytes($value)
 $f=[IO.File]::Open($path,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
 try{$f.Write($bytes,0,$bytes.Length)}finally{$f.Dispose()}
}
$m=[IO.File]::ReadAllText($manifestPath)|ConvertFrom-Json
$exeHash=Hash $exe;$runnerHash=Hash $PSCommandPath
if($m.schema -ne 1 -or $exeHash -ne $m.files.'op4-probe-arm64.exe' -or $runnerHash -ne $m.files.'invoke.ps1'){throw 'package source binding mismatch'}
$kmd=Join-Path $env:SystemRoot 'System32\drivers\AppleAgxWddm.sys';$kmdHash=Hash $kmd
if($kmdHash -ne $ExpectedKmdSha256){throw 'installed driver file hash mismatch'}
$null=New-Item -ItemType Directory -Path $RunDir
$r=[ordered]@{schema=1;kind='op4-probe-capture';run_id=$RunId;luid=$Luid;package_sha256=(Hash $manifestPath);runner_sha256=$runnerHash;probe_sha256_before=$exeHash;probe_sha256_after=$null;kmd_sha256_before=$kmdHash;kmd_sha256_after=$null;started=$false;natural_exit=$false;process_terminated=$false;timed_out=$false;killed=$false;capture_complete=$false;execution_ok=$false;exit_code=$null;elapsed_ms=0;taskkill_exit=$null;pid=$null;stdout_file='stdout.json';stderr_file='stderr.txt';stdout_sha256=$null;stderr_sha256=$null;errors=@()}
$p=[Diagnostics.Process]::new();$o=$null;$e=$null;$stdout='';$stderr='';$clock=[Diagnostics.Stopwatch]::StartNew()
try{
 $i=[Diagnostics.ProcessStartInfo]::new();$i.FileName=$exe;$i.Arguments="--run --luid $Luid --run-id $RunId";$i.WorkingDirectory=$PSScriptRoot
 $i.UseShellExecute=$false;$i.CreateNoWindow=$true;$i.RedirectStandardOutput=$true;$i.RedirectStandardError=$true;$p.StartInfo=$i
 if(-not $p.Start()){throw 'probe did not start'}
 $r.started=$true;$r.pid=$p.Id;$o=$p.StandardOutput.ReadToEndAsync();$e=$p.StandardError.ReadToEndAsync()
 $r.natural_exit=$p.WaitForExit(30000);$r.timed_out=(-not $r.natural_exit)
 if($r.natural_exit){$r.process_terminated=$true;$r.exit_code=$p.ExitCode}else{$r.errors+= 'probe timeout'}
}catch{$r.errors+=$_.Exception.Message}
finally{
 if($r.started -and -not $r.natural_exit){
  $r.killed=$true
  try{
   $ki=[Diagnostics.ProcessStartInfo]::new();$ki.FileName=Join-Path $env:SystemRoot 'System32\taskkill.exe';$ki.Arguments="/PID $($p.Id) /T /F";$ki.UseShellExecute=$false;$ki.CreateNoWindow=$true
   $kp=[Diagnostics.Process]::new();$kp.StartInfo=$ki
   if($kp.Start()){
    if($kp.WaitForExit(5000)){$r.taskkill_exit=$kp.ExitCode}else{$kp.Kill();$null=$kp.WaitForExit(2000);$r.errors+='taskkill timeout'}
   }
   $ended=$p.WaitForExit(5000);$r.process_terminated=($r.taskkill_exit -eq 0 -and $ended)
   if(-not $r.process_terminated){$r.errors+='process-tree termination not verified'}
  }catch{$r.errors+=$_.Exception.Message}
 }
 try{
  $oc=($null -ne $o -and $o.Wait(2000));$ec=($null -ne $e -and $e.Wait(2000))
  if($oc){$stdout=$o.Result};if($ec){$stderr=$e.Result};$r.capture_complete=($oc -and $ec)
  if(-not $r.capture_complete){$r.errors+='incomplete capture';if($r.started){$p.StandardOutput.Close();$p.StandardError.Close()}}
 }catch{$r.errors+=$_.Exception.Message}
 $clock.Stop();$r.elapsed_ms=$clock.ElapsedMilliseconds
 try{$r.probe_sha256_after=Hash $exe;$r.kmd_sha256_after=Hash $kmd}catch{$r.errors+=$_.Exception.Message}
 $r.execution_ok=($r.started -and $r.natural_exit -and $r.process_terminated -and -not $r.killed -and $r.capture_complete -and $r.exit_code -eq 0 -and $r.elapsed_ms -lt 30000 -and $r.errors.Count -eq 0 -and $r.probe_sha256_after -eq $exeHash -and $r.kmd_sha256_after -eq $kmdHash)
 WriteNew (Join-Path $RunDir 'stdout.json') $stdout;WriteNew (Join-Path $RunDir 'stderr.txt') $stderr
 $r.stdout_sha256=Hash (Join-Path $RunDir 'stdout.json');$r.stderr_sha256=Hash (Join-Path $RunDir 'stderr.txt')
 WriteNew (Join-Path $RunDir 'receipt.json') ($r|ConvertTo-Json -Depth 8)
}
$r|ConvertTo-Json -Depth 8
if(-not $r.execution_ok){exit 1}
# Successful process capture is not qualification. Run the independent host oracle.
