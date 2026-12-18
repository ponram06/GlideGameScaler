$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
foreach($script in 'bin/History.ps1','bin/Record.ps1','bin/Report.ps1'){
 [void][scriptblock]::Create((Get-Content -LiteralPath $script -Raw))
}
foreach($mode in '--test-eco','--test-dwm','--test-fast','--test-fsr','--test-flow'){
 $p=Start-Process .\bin\Glide.exe -ArgumentList $mode -PassThru
 if(!$p.WaitForExit(20000)){throw "Timeout for $mode"}
 if($p.ExitCode){throw "$mode failed. See bin/test.log."}
 Write-Output "$mode passed"
 Get-Content .\bin\test.log
}
