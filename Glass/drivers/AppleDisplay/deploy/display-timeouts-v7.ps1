# SPDX-License-Identifier: MIT
$ErrorActionPreference='Stop'
$script:TimeoutRecord='C:\AuroraSilicon\staging\j813-display-timeouts-v7.json'
function Invoke-PowerCfg([string[]]$Arguments) {
 $text=(& powercfg.exe @Arguments | Out-String)
 if($LASTEXITCODE -ne 0){throw ('powercfg failed: '+($Arguments -join ' '))}
 $text
}
function Get-PowerScheme {
 $text=Invoke-PowerCfg @('/getactivescheme')
 if($text -notmatch '[0-9a-fA-F]{8}-(?:[0-9a-fA-F]{4}-){3}[0-9a-fA-F]{12}'){throw 'cannot read active power scheme'}
 $matches[0].ToLowerInvariant()
}
function Get-DisplayTimeouts([string]$Scheme) {
 $values=[ordered]@{}
 foreach($name in 'VIDEOIDLE','VIDEOCONLOCK') {
  $text=Invoke-PowerCfg @('/qh',$Scheme,'SUB_VIDEO',$name)
  foreach($which in 'AC','DC') {
   if($text -notmatch ('Current '+$which+' Power Setting Index:\s*0x([0-9a-fA-F]+)')){throw ('cannot read '+$name+' '+$which)}
   $values[$name+'_'+$which]=[Convert]::ToUInt32($matches[1],16)
  }
 }
 [pscustomobject]$values
}
function Assert-TimeoutRecord($Record) {
 if($Record.schema -ne 1 -or [string]$Record.scheme -notmatch '^[0-9a-fA-F]{8}-(?:[0-9a-fA-F]{4}-){3}[0-9a-fA-F]{12}$'){throw 'invalid saved timeout record'}
 foreach($key in 'VIDEOIDLE_AC','VIDEOIDLE_DC','VIDEOCONLOCK_AC','VIDEOCONLOCK_DC') {
  if($null -eq $Record.values.$key -or [string]$Record.values.$key -notmatch '^\d+$' -or [decimal]$Record.values.$key -gt [uint32]::MaxValue){throw ('invalid saved timeout '+$key)}
 }
}
function Set-DisplayTimeoutValues([string]$Scheme,$Values) {
 foreach($name in 'VIDEOIDLE','VIDEOCONLOCK') {
  foreach($which in 'AC','DC') {
   $verb=if($which -eq 'AC'){'/setacvalueindex'}else{'/setdcvalueindex'}
   $key=$name+'_'+$which
   Invoke-PowerCfg @($verb,$Scheme,'SUB_VIDEO',$name,[string]$Values.$key)|Out-Null
  }
 }
 if((Get-PowerScheme) -eq $Scheme){Invoke-PowerCfg @('/setactive',$Scheme)|Out-Null}
 $rb=Get-DisplayTimeouts $Scheme
 foreach($key in 'VIDEOIDLE_AC','VIDEOIDLE_DC','VIDEOCONLOCK_AC','VIDEOCONLOCK_DC') {
  if($rb.$key -ne $Values.$key){throw ('timeout readback mismatch: '+$key)}
 }
 $rb
}
function Restore-DisplayTimeouts {
 if(-not(Test-Path -LiteralPath $script:TimeoutRecord)){return @{ok=$true;nothing_saved=$true}}
 $record=[IO.File]::ReadAllText($script:TimeoutRecord)|ConvertFrom-Json
 Assert-TimeoutRecord $record
 $rb=Set-DisplayTimeoutValues $record.scheme $record.values
 $archive=$script:TimeoutRecord+'.restored-'+[Guid]::NewGuid().ToString('N')
 Move-Item -LiteralPath $script:TimeoutRecord -Destination $archive
 @{ok=$true;scheme=$record.scheme;readback=$rb;archived=$archive}
}
function Set-DisplayTimeouts {
 $scheme=Get-PowerScheme
 $cur=Get-DisplayTimeouts $scheme
 if(Test-Path -LiteralPath $script:TimeoutRecord){throw 'an unrestored timeout record exists; restore it before arming'}
 $record=[ordered]@{schema=1;scheme=$scheme;values=$cur}
 Assert-TimeoutRecord ([pscustomobject]$record)
 [IO.Directory]::CreateDirectory([IO.Path]::GetDirectoryName($script:TimeoutRecord))|Out-Null
 $stream=[IO.File]::Open($script:TimeoutRecord,[IO.FileMode]::CreateNew,[IO.FileAccess]::Write,[IO.FileShare]::None)
 try { $bytes=[Text.Encoding]::UTF8.GetBytes(($record|ConvertTo-Json -Compress -Depth 4));$stream.Write($bytes,0,$bytes.Length);$stream.Flush($true) } finally {$stream.Dispose()}
 try {
  if((Get-PowerScheme) -ne $scheme){throw 'power scheme changed before timeout setup'}
  $target=[pscustomobject]@{VIDEOIDLE_AC=0;VIDEOIDLE_DC=0;VIDEOCONLOCK_AC=86400;VIDEOCONLOCK_DC=86400}
  $rb=Set-DisplayTimeoutValues $scheme $target
  if((Get-PowerScheme) -ne $scheme){throw 'power scheme changed during timeout setup'}
  @{ok=$true;scheme=$scheme;previous=$cur;readback=$rb}
 } catch {
  $errorText=$_.Exception.Message
  try{$rollback=Restore-DisplayTimeouts}catch{throw ($errorText+'; rollback failed: '+$_.Exception.Message)}
  throw ($errorText+'; originals restored')
 }
}
function Get-ConsoleDisplayState {
 if(-not('J813ConsoleDisplayV7' -as [type])) {
 Add-Type -TypeDefinition @'
using System; using System.Runtime.InteropServices; using System.Threading;
public static class J813ConsoleDisplayV7 {
 [UnmanagedFunctionPointer(CallingConvention.Winapi)] public delegate uint CB(IntPtr c,uint t,IntPtr s);
 [StructLayout(LayoutKind.Sequential)] public struct SUB {public CB Callback; public IntPtr Context;}
 [DllImport("powrprof.dll")] static extern uint PowerSettingRegisterNotification(ref Guid g,uint f,ref SUB s,out IntPtr h);
 [DllImport("powrprof.dll")] static extern uint PowerSettingUnregisterNotification(IntPtr h);
 static readonly object sync=new object();
 public static int Query() { lock(sync) {
  int value=-1; using(var ev=new ManualResetEvent(false)) {
   CB cb=(c,t,s)=>{if(t==0x8013 && s!=IntPtr.Zero && Marshal.ReadInt32(s,16)==4){Interlocked.Exchange(ref value,Marshal.ReadInt32(s,20));ev.Set();}return 0;};
   var guid=new Guid("6fe69556-704a-47a0-8f24-c28d936fda47");var sub=new SUB{Callback=cb,Context=IntPtr.Zero};IntPtr h;
   uint rc=PowerSettingRegisterNotification(ref guid,2,ref sub,out h);if(rc!=0)return -1;
   try{if(!ev.WaitOne(3000))return -1;return Interlocked.CompareExchange(ref value,0,0);}
   finally{PowerSettingUnregisterNotification(h);GC.KeepAlive(cb);}
  }
 }}
}
'@
 }
 [J813ConsoleDisplayV7]::Query()
}
