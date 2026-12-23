param([string]$Root=(Join-Path $PSScriptRoot 'runs'))
$ErrorActionPreference='Stop'
function Show-Value($v){
 if([string]::IsNullOrWhiteSpace([string]$v)){return '&mdash;'}
 [Net.WebUtility]::HtmlEncode([string]$v)
}
$items=foreach($dir in Get-ChildItem -LiteralPath $Root -Directory | Sort-Object Name -Descending){
 if($dir.Name -notmatch '^\d{8}-\d{6}-(before|after|windows|display|check)$'){continue}
 $csv=Join-Path $dir.FullName 'summary.csv'
 if(!(Test-Path $csv) -or (Test-Path (Join-Path $dir.FullName 'incomplete.txt'))){continue}
 $data=@(Import-Csv -LiteralPath $csv)
 $game=$data | Where-Object Application -ne 'Glide.exe' | Select-Object -First 1
 $onlyOutput=!$game
 if($onlyOutput){
  if($data[0].Output -ne 'Scaler only'){continue}
  $game=[pscustomobject]@{Run='after';Application=$data[0].Game;SpanSeconds=$data[0].SpanSeconds;System3DPercent=$data[0].System3DPercent}
 }
 $output=$game
 if($game.Run -eq 'after'){$output=$data | Where-Object Application -eq 'Glide.exe' | Select-Object -First 1}
 if($game.Run -eq 'windows'){$output=$null}
 $name=Show-Value $game.Application
 $date=[datetime]::ParseExact($dir.Name.Substring(0,15),'yyyyMMdd-HHmmss',[cultureinfo]::InvariantCulture).ToString('dd MMM HH:mm')
 $mode=switch($game.Run){'before'{'Baseline'} 'check'{'Game only'} 'windows'{'Windows'} 'display'{'Display'} 'after'{'Capture'}}
 $profile=Join-Path $dir.FullName 'mode.txt'
 if(Test-Path $profile){$mode=Show-Value (Get-Content $profile -First 1)}
 $warning=''
 if($game.Coverage -ne 'Complete' -or ($game.Run -eq 'after' -and $output.Coverage -ne 'Complete')){$warning='Check coverage'}
 if($onlyOutput){$warning='Output only'}
 $cells=foreach($v in @($game.PresentFPS,$game.Slowest1PctFPS,$output.DisplayFPS,$game.MeanMs,$game.P99Ms,$output.DisplayP99Ms,$output.MaxDisplayMs,$game.PresentOver100Ms,$game.Game3DPercent,$game.System3DPercent,$game.ProcessInputEstimateMs)){
   "<td>$(Show-Value $v)</td>"
 }
 "<tr><td><b>$name</b><small>$date</small></td><td><a href='./$($dir.Name)/summary.csv'>$mode</a><small>$(Show-Value $game.SpanSeconds) s $warning</small></td>$($cells -join '')</tr>"
}
$page=@"
<!doctype html><html lang="en"><meta charset="utf-8"><meta name="viewport" content="width=device-width">
<meta http-equiv="Content-Security-Policy" content="default-src 'none'; style-src 'unsafe-inline'">
<title>Glide | Benchmark history</title>
<style>
body{background:#0f141d;color:#eef3fa;font:16px/1.5 'Segoe UI',sans-serif;max-width:1120px;margin:6vh auto;padding:0 3vw}
h1{font-size:32px;margin:8px 0}strong,a{color:#6befc5}section{overflow:auto;border-radius:14px;background:#1b2330;margin:32px 0}
table{width:100%;border-collapse:collapse;font-variant-numeric:tabular-nums}td,th{padding:16px 12px;text-align:right;border-bottom:1px solid #344051}
td:nth-child(-n+2),th:nth-child(-n+2){text-align:left}th,small,p{color:#afc0d4}small{display:block;white-space:nowrap}th{font-size:13px}p{max-width:82ch}
</style><body><strong>GLIDE &nbsp; / &nbsp; LOCAL RESULTS</strong><h1>Benchmark history</h1>
<p>Compare the same game, route and render scale. Open a mode to see its CSV. A dash means the measurement is unavailable.</p>
<section><table><thead><tr><th>Game</th><th>Mode</th><th>Game<br>FPS</th><th>Slowest 1%<br>FPS</th><th>Display<br>FPS</th><th>Mean<br>ms</th><th>Game p99<br>ms</th><th>Display p99<br>ms</th><th>Worst display<br>ms</th><th>Game gaps<br>&gt;100 ms</th><th>Game 3D<br>%</th><th>System 3D<br>%</th><th>Input est.<br>ms</th></tr></thead>
<tbody>$($items -join '')</tbody></table></section>
<h2>How to read the results</h2>
<p>Game FPS counts presentation events. Display FPS follows the visible swap chain. Windows mode uses the compositor, so it has no separately measured Glide output. Its mode label records the requested test.</p>
<p>Slowest 1% FPS converts the mean of the longest 1% of game submission intervals to FPS. It needs at least 100 intervals. A lower p99 in milliseconds means shorter gaps. Game 3D tracks the game's busiest 3D engine, while System 3D includes other processes. PresentOver500Ms in the CSV counts intervals of at least half a second.</p>
<p>Input estimates are process-level events. They cannot establish controller-to-screen delay through a scaler. If the picture feels delayed, leave Motion Flow off and compare with Game only.</p></body></html>
"@
$page | Set-Content -LiteralPath (Join-Path $Root 'index.html') -Encoding UTF8
