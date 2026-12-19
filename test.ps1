param([switch]$Soak)
$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
foreach($script in 'bin/History.ps1','bin/Record.ps1','bin/Report.ps1','bin/Uncharted.ps1'){
 [void][scriptblock]::Create((Get-Content -LiteralPath $script -Raw))
}
$policy=Start-Process .\bin\Glide.exe -ArgumentList '--test-learning' -WindowStyle Hidden -PassThru
if(!$policy.WaitForExit(10000) -or $policy.ExitCode){throw "Learning fixture failed at line $($policy.ExitCode)"}
Write-Output 'Learning policy, local storage and profile isolation tests passed.'
foreach($mode in '--test-eco','--test-guard','--test-dwm','--test-fast','--test-fsr','--test-flow'){
 $p=Start-Process .\bin\Glide.exe -ArgumentList $mode -PassThru
 if(!$p.WaitForExit(20000)){throw "Timeout for $mode"}
 if($p.ExitCode){throw "$mode failed. See bin/test.log."}
 Write-Output "$mode passed"
 Get-Content .\bin\test.log
 if($mode -eq '--test-guard'){
  $guard=Get-Content bin/runs/guard-test/last-session.txt -Raw|ConvertFrom-StringData
  if($guard.GamePID -ne $p.Id -or $guard.Fallback -ne 'test' -or [int]$guard.CapturePhaseMs -lt 1700 -or
     $guard.End -ne 'stopped' -or [int]$guard.SourceFrames -lt 12){throw 'Missing Eco to DWM transition'}
  Write-Output "Glide working set $($guard.EcoWorkingSetMiB) to $($guard.GlideWorkingSetMiB) MiB, local GPU $($guard.EcoGpuLocalMiB) to $($guard.GlideGpuLocalMiB) MiB (-1 if unavailable)."
 }
}
if($Soak){
 $p=Start-Process .\bin\Glide.exe -ArgumentList '--test-soak' -PassThru
 $peak=0
 $clock=[Diagnostics.Stopwatch]::StartNew()
 while(!$p.WaitForExit(1000)){
  if($clock.Elapsed.TotalSeconds -gt 50){throw 'Eco soak test timed out'}
  $p.Refresh()
  $peak=[math]::Max([long]$peak,[long]$p.WorkingSet64)
 }
 Get-Content .\bin\test.log
 if($p.ExitCode){throw "Eco soak failed ($($p.ExitCode))"}
 $dir='bin/runs/self-test'
 $session=Get-Content "$dir/last-session.txt" -Raw |ConvertFrom-StringData
 if($session.GamePID -ne $p.Id -or $session.End -ne 'stopped'){throw 'Missing final diagnostic checkpoint'}
 if($session.ProcessCounterAvailable -eq '1'){
  $rates=@(Import-Csv "$dir/last-rates.csv" | Where-Object {[double]$_.ProcessFramesPerSecond -gt 0})
  if($rates.Count -lt 10){throw 'Missing process frame counter samples from test panel'}
  Write-Output "Recorded $($rates.Count) nonzero Windows counter samples in the test panel."
  if($rates.Count -ge 20 -and $session.PowerChanges -eq '0'){
   if(!(Select-String -Path bin/test.log -Pattern 'Next: ' -Quiet)){throw 'No Auto choice after the test session'}
   Write-Output 'Auto scored the test panel and chose a mode for the next activation.'
  }
 }
 $events=@(Import-Csv "$dir/last-stalls.csv" | Where-Object SessionStart -eq $session.Started)
 if(!$events.Count -or $events.Count -ne [int]$session.Events){throw 'Missing capture gaps from deliberate test pauses'}
 Write-Output "Eco soak passed. $($events.Count) gaps including deliberate pauses. Peak sampled working set $([math]::Round($peak/1MB,1)) MiB."
}
