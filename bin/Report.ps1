param([Parameter(Mandatory)][string]$Folder,[string]$Game='u4.exe',[string]$Run='unknown',
      [int]$ExpectedSeconds=60,[int]$GamePid=0,[int]$ScalerPid=0)
$ErrorActionPreference='Stop'
if(Test-Path (Join-Path $Folder 'incomplete.txt')){throw 'This run was marked incomplete.'}
function Get-Mean($Values){
 if($Values.Count){[math]::Round(($Values | Measure-Object -Average).Average,2)}
}
function Get-Rate($Values){
 if($Values.Count -ge 2){[math]::Round(1000.0/($Values | Measure-Object -Average).Average,2)}
}
function Get-SlowestRate($Sorted){
 if($Sorted.Count -lt 100){return}
 $n=[int][math]::Ceiling($Sorted.Count/100.0)
 $sum=0.0
 for($i=1;$i -le $n;$i++){$sum+=$Sorted[-$i]}
 [math]::Round(1000.0*$n/$sum,2)
}
function Get-Values($Rows,$Field,[switch]$IncludeZero){
 foreach($r in $Rows){
  $value=0.0
  if([double]::TryParse($r.$Field,[Globalization.NumberStyles]::Float,[cultureinfo]::InvariantCulture,[ref]$value) -and
     ![double]::IsInfinity($value) -and ($value -gt 0 -or ($IncludeZero -and $value -eq 0))){$value}
 }
}
$gpuFile=Join-Path $Folder 'gpu.csv'
if(Test-Path $gpuFile){
 $samples=@(Import-Csv $gpuFile)
 $busy=Get-Mean @(Get-Values $samples Busy3D -IncludeZero)
 $gameBusy=Get-Mean @(Get-Values $samples Game3D -IncludeZero)
 $memory=@(Get-Values $samples AvailableMB -IncludeZero)
 $pages=@(Get-Values $samples PagesInputPerSec -IncludeZero)
 $shared=@(Get-Values $samples SharedGpuBytes -IncludeZero)
 $processors=@(Get-Values $samples CPUPercent -IncludeZero)
}
$data=@(Import-Csv (Join-Path $Folder 'frames.csv') | Where-Object {
 ($_.Application -eq $Game -and (!$GamePid -or $_.ProcessID -eq $GamePid)) -or
 ($Run -eq 'after' -and $_.Application -eq 'Glide.exe' -and (!$ScalerPid -or $_.ProcessID -eq $ScalerPid))
})
if(!$data.Count){throw 'No presents captured. Check the process name and game state.'}
# ETW can flush older game events when recording begins. Restrict both
# processes to the scaler's active interval for an overlay comparison.
# The Direct2D panel also presents on an 800 ms UI timer. It is not game output.
$overlay=@()
if($Run -eq 'after'){
 $candidates=$data | Where-Object Application -eq 'Glide.exe' | Group-Object ProcessID,SwapChainAddress | Sort-Object Count -Descending
 foreach($candidate in $candidates){
  $intervals=@(Get-Values $candidate.Group 'MsBetweenPresents')
  if($intervals.Count -lt 2){continue}
  $panelTicks=@($intervals | Where-Object {$_ -ge 760 -and $_ -le 880}).Count
  if($panelTicks -gt $intervals.Count*0.8){continue}
  $overlay=@($candidate.Group)
  break
 }
}
$data=@($data | Where-Object Application -ne 'Glide.exe') + $overlay
if($Run -eq 'after' -and $overlay.Count -gt 1){
 $first=[double]$overlay[0].TimeInMs
 $last=[double]$overlay[-1].TimeInMs
 $data=@($data | Where-Object {[double]$_.TimeInMs -ge $first -and [double]$_.TimeInMs -le $last})
}
$results=foreach($app in @($Game,'Glide.exe') | Select-Object -Unique){
 $chain=$data | Where-Object Application -eq $app | Group-Object ProcessID,SwapChainAddress | Sort-Object Count -Descending | Select-Object -First 1
 if(!$chain){
  if($app -ne 'Glide.exe' -or $Run -eq 'after'){Write-Warning "No presents for $app"}
  continue
 }
 $rows=$chain.Group
 $times=@(Get-Values $rows 'MsBetweenPresents' | Sort-Object)
 $display=@(Get-Values $rows 'DisplayedTime')
 if(!$display.Count){$display=@(Get-Values $rows 'MsBetweenDisplayChange')}
 $sortedDisplay=@($display | Sort-Object)
 $clicks=@(Get-Values $rows 'MsClickToPhotonLatency')
 $inputs=@(Get-Values $rows 'MsAllInputToPhotonLatency')
 $render=@(Get-Values $rows 'MsGPUBusy')
 $span=[math]::Round(([double]$rows[-1].TimeInMs-[double]$rows[0].TimeInMs)/1000,2)
 if(!$clicks.Count){$clicks=@(Get-Values $rows 'ClickToPhotonLatency')}
 [pscustomobject]@{
 Run=$Run
 Game=$Game
 Application=$app
 ProcessID=$rows[0].ProcessID
 Presents=$rows.Count
 SpanSeconds=$span
 Coverage=$(if($span -lt .95*$ExpectedSeconds){'Partial'}else{'Complete'})
 PresentFPS=Get-Rate $times
 Slowest1PctFPS=Get-SlowestRate $times
 PresentP95Ms=$(if($times.Count){$times[[math]::Ceiling(.95*$times.Count)-1]})
 Output=$(if($Run -eq 'windows'){'DWM - output untracked'}elseif($Run -eq 'display'){'Native display'}elseif($app -eq 'Glide.exe'){'Scaler'}elseif($overlay.Count){'Covered game'}else{'Game'})
 DisplayFPS=$(if($Run -ne 'windows'){Get-Rate $display})
 DisplayP99Ms=$(if($Run -ne 'windows' -and $sortedDisplay.Count){$sortedDisplay[[math]::Ceiling(.99*$sortedDisplay.Count)-1]})
 DisplayIntervals=$(if($Run -ne 'windows'){$display.Count})
 DisplayOver50Ms=$(if($Run -ne 'windows' -and $display.Count){@($display | Where-Object {$_ -gt 50}).Count})
 MaxPresentMs=$(if($times.Count){$times[-1]})
 MaxDisplayMs=$(if($Run -ne 'windows' -and $sortedDisplay.Count){$sortedDisplay[-1]})
 PresentOver100Ms=$(if($times.Count){@($times | Where-Object {$_ -gt 100}).Count})
 PresentOver500Ms=$(if($times.Count){@($times | Where-Object {$_ -ge 500}).Count})
 MeanMs=Get-Mean $times
 P99Ms=$(if($times.Count){$times[[math]::Ceiling(.99*$times.Count)-1]})
 System3DPercent=$busy
 Game3DPercent=$(if($app -eq $Game){$gameBusy})
 LowestAvailableMB=$(if($memory.Count){($memory | Measure-Object -Minimum).Minimum})
 PeakPagesInputPerSec=$(if($pages.Count){($pages|Measure-Object -Maximum).Maximum})
 PeakSharedGpuMB=$(if($shared.Count){[math]::Round(($shared|Measure-Object -Maximum).Maximum/1MB)})
 MeanCPUPercent=Get-Mean $processors
 MeanGpuBusyMs=Get-Mean $render
 ProcessInputEstimateMs=Get-Mean $inputs
 InputSamples=$inputs.Count
 ClickEstMs=$(if($app -ne 'Glide.exe' -and $Run -in 'before','check','display','after'){Get-Mean $clicks})
 ClickEvents=$clicks.Count
 }
}
if(!$results){throw 'No matching game or scaler swap chain.'}
if($results.Application -notcontains $Game){
 if($Run -ne 'after' -or !$overlay.Count){throw 'No game data captured.'}
 Write-Warning 'Output only. Game presents and process input timing are unavailable.'
 $results.Output='Scaler only'
}
if($Run -eq 'after' -and $results.Application -notcontains 'Glide.exe'){
 Write-Warning 'No active Glide output recorded. Treat this as a game-only run.'
}
$results | Export-Csv (Join-Path $Folder 'summary.csv') -NoTypeInformation
$results | Format-List
Write-Host "Saved $Folder"
