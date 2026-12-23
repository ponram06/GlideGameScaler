param(
 [ValidateSet('before','after','check','windows','display')][string]$Run='before',
 [string]$Game='u4.exe',
 [ValidateSet('Eco','FSR1','FastSharp','Flow','Display','Windows','Direct3D','Detail','Blend','Control','Unspecified')][string]$Mode='Unspecified',
 [ValidateRange(3,180)][int]$Seconds=60,
 [ValidateRange(0,60)][int]$Delay=12,
 [string]$GamePath='',
 [int]$ScalerPid=0
)
$ErrorActionPreference='Stop'
if($Game -notmatch '^[\w .()\-]+\.exe$' -or $Game.StartsWith('-')){throw 'Enter just the process filename including .exe'}
$tool=Join-Path $PSScriptRoot 'PresentMon.exe'
if((Get-FileHash $tool).Hash -ne '809C339627136CB618B1C702A330045614D90BED42A9A4C74F0D817D8142845A'){throw 'Unexpected PresentMon version'}
$target=@(Get-Process -Name ([IO.Path]::GetFileNameWithoutExtension($Game)) -ErrorAction SilentlyContinue)
if($GamePath){$target=@($target | Where-Object {$_.Path -eq $GamePath})}
if(!$target.Count){throw "Start $Game before recording"}
if($target.Count -ne 1){throw "Multiple instances of $Game detected. Select one instance before recording."}
$gamePid=$target[0].Id
$folder=Join-Path $PSScriptRoot ('runs\'+(Get-Date -Format yyyyMMdd-HHmmss)+'-'+$Run)
New-Item -ItemType Directory -Path $folder | Out-Null
if($Mode -ne 'Unspecified'){$Mode | Set-Content (Join-Path $folder 'mode.txt')}
$raw=Join-Path $folder 'frames.csv'
$filter=if($Run -eq 'after'){'--process_name "'+$Game+'" --process_name Glide.exe'}else{'--process_id '+$gamePid}
$arguments=$filter+' --timed '+$Seconds+' --delay '+$Delay+' --terminate_after_timed --no_console_stats --session_name Glide'+$PID+' --output_file "'+$raw+'"'
# Only the signed recorder requests elevation. No permanent privilege changes.
$process=Start-Process -FilePath $tool -ArgumentList $arguments -WorkingDirectory $PSScriptRoot -Verb RunAs -WindowStyle Hidden -PassThru
Write-Host "Return to the game now. Capture starts in $Delay seconds."
Start-Sleep -Seconds $Delay
if($process.HasExited){throw "Recorder stopped early. Exit $($process.ExitCode)"}
[System.Media.SystemSounds]::Asterisk.Play()
$gpu=@()
$clock=[Diagnostics.Stopwatch]::StartNew()
while(!$process.HasExited -and $clock.Elapsed.TotalSeconds -lt $Seconds){
 try{
  $paths=@('\GPU Engine(*engtype_3D)\Utilization Percentage','\Memory\Available MBytes','\Memory\Pages Input/sec',
           '\Processor(_Total)\% Processor Time','\GPU Adapter Memory(*)\Shared Usage','\PhysicalDisk(_Total)\Avg. Disk sec/Read')
  $sample=Get-Counter -Counter $paths -ErrorAction SilentlyContinue
  if(!$sample){throw 'No performance counters'}
  $valid=@($sample.CounterSamples | Where-Object Status -in 0,1)
  function Get-PeakCounter($suffix){
   $peak=($valid | Where-Object Path -like "*\$suffix" | Measure-Object CookedValue -Maximum).Maximum
   if($null -ne $peak){[math]::Round($peak,3)}
  }
  $engines=@($valid | Where-Object Path -like '*\utilization percentage')
  $totals=$engines | Group-Object { $_.InstanceName -replace '^pid_\d+_','' } | ForEach-Object {($_.Group | Measure-Object CookedValue -Sum).Sum}
  $gamePeak=($engines | Where-Object InstanceName -like "pid_${gamePid}_*" | Measure-Object CookedValue -Maximum).Maximum
  $gpu+=[pscustomobject]@{
   Seconds=[math]::Round($clock.Elapsed.TotalSeconds,2)
   Busy3D=$(if($null -ne $totals){[math]::Min(100.0,[double]($totals|Measure-Object -Maximum).Maximum)})
   Game3D=$(if($null -ne $gamePeak){[math]::Min(100.0,[double]$gamePeak)})
   AvailableMB=Get-PeakCounter 'available mbytes'
   PagesInputPerSec=Get-PeakCounter 'pages input/sec'
   CPUPercent=Get-PeakCounter '% processor time'
   SharedGpuBytes=Get-PeakCounter 'shared usage'
   DiskReadSeconds=Get-PeakCounter 'avg. disk sec/read'
  }
 }catch{Start-Sleep -Milliseconds 900}
 Start-Sleep -Milliseconds 100
}
if(!$process.WaitForExit(15000)){throw 'Recorder did not finish in time'}
[System.Media.SystemSounds]::Exclamation.Play()
if($gpu.Count){$gpu | Export-Csv (Join-Path $folder 'gpu.csv') -NoTypeInformation}
if($target[0].HasExited){
 'The original game process exited. Exclude this recording from comparisons.' | Set-Content (Join-Path $folder 'incomplete.txt')
 throw 'Game exited during the recording. No result will be reported.'
}
if($process.ExitCode -ne 0 -or !(Test-Path $raw)){throw "PresentMon failed. Exit $($process.ExitCode)"}
& (Join-Path $PSScriptRoot 'Report.ps1') -Folder $folder -Game $Game -Run $Run -ExpectedSeconds $Seconds -GamePid $gamePid -ScalerPid $ScalerPid
& (Join-Path $PSScriptRoot 'History.ps1')
# Compact only the completed trace, outside the measured interval. The CSV
# stays directly readable. Unsupported volumes keep the original file.
try {
 if((Get-Item -LiteralPath $raw).Length -ge 128KB){
  & "$env:SystemRoot\System32\compact.exe" /C /Q /I $raw | Out-Null
 }
} catch { Write-Verbose "Trace compression unavailable." }
