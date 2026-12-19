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
 $samples=@(Import-Csv "$dir/last-rates.csv")
 $rates=@($samples | Where-Object {[double]$_.EffectiveFPS -gt 0})
 if($rates.Count -lt 20){throw 'Missing capture or process rate samples from test panel'}
 Write-Output "Recorded $($rates.Count) effective samples and $($session.ProcessSamples) Windows counter samples."
 if($session.PowerChanges -eq '0'){
   if(!(Select-String -Path bin/test.log -Pattern 'Next: ' -Quiet)){throw 'No Auto choice after the test session'}
   Write-Output 'Auto scored the test panel and chose a mode for the next activation.'
 }
 $events=@(Import-Csv "$dir/last-stalls.csv" | Where-Object SessionStart -eq $session.Started)
 if(!$events.Count -or $events.Count -ne [int]$session.Events){throw 'Missing capture gaps from deliberate test pauses'}
 Write-Output "Eco soak passed. $($events.Count) gaps including deliberate pauses. Peak sampled working set $([math]::Round($peak/1MB,1)) MiB."
 # Real DWM and capture windows. Suppress just the optional process query.
 $p=Start-Process .\bin\Glide.exe -ArgumentList '--test-rescue' -PassThru
 if(!$p.WaitForExit(70000) -or $p.ExitCode){throw 'Automatic recovery test failed. See bin/test.log.'}
 $dir='bin/runs/rescue-test'
 $session=Get-Content "$dir/last-session.txt" -Raw |ConvertFrom-StringData
 if($session.GamePID -ne $p.Id -or $session.ModeId -ne '5' -or $session.ProcessSamples -ne '0'){
  throw 'Expected Eco after an unmeasurable Windows trial'
 }
 $rates=@(Import-Csv "$dir/last-rates.csv")
 if(@($rates | Where-Object {$_.ProcessFramesPerSecond}).Count -or
    @($rates | Where-Object {$_.Source -eq 'capture' -and [double]$_.CaptureFPS -gt 0}).Count -lt 20){
  throw 'Missing or mislabeled capture fallback'
 }
 $saved=@(Get-ChildItem "$dir/sessions/learn-panel-$($p.Id)-*/*/last-session.txt" |
          Sort-Object FullName | Select-Object -Last 2)
 if($saved.Count -ne 2 -or !(Select-String -Path $saved[0].FullName -Pattern '^ModeId=4$' -Quiet)){
  throw 'Missing archived Windows phase'
 }
 Write-Output 'Auto switched from Windows to Eco and scored capture without a process counter.'
}
