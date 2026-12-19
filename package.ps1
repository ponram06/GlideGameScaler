$ErrorActionPreference='Stop'
Set-Location $PSScriptRoot
$files=@('Glide.exe','GlideLimiter.exe','Dynamic.ps1','PresentMon.exe','PresentMon-LICENSE.txt','History.ps1','Record.ps1','Report.ps1','Uncharted.ps1')
if((Get-FileHash bin/PresentMon.exe).Hash -ne '809C339627136CB618B1C702A330045614D90BED42A9A4C74F0D817D8142845A'){throw 'Unexpected recorder'}
$stage=Join-Path '.sdk' ([guid]::NewGuid().ToString())
$folder=New-Item -ItemType Directory -Path (Join-Path $stage 'bin')
try {
foreach($f in $files){Copy-Item -LiteralPath (Join-Path 'bin' $f) -Destination $folder.FullName}
Copy-Item -LiteralPath 'README.md' -Destination $stage
Compress-Archive -Path "$stage/*" -DestinationPath Glide-x64.zip -Force
$expected=@('README.md')+@($files | ForEach-Object {"bin/$_"})
$actual=tar.exe -tf Glide-x64.zip
if(Compare-Object $expected $actual){throw 'Unexpected archive contents'}
Get-FileHash Glide-x64.zip
} finally {
    # Only remove this build's named copies. Never walk a user folder or a junction.
    foreach($f in $files) {
        $copy=Join-Path $folder.FullName $f
        if(Test-Path -LiteralPath $copy -PathType Leaf){Remove-Item -LiteralPath $copy}
    }
    $readme=Join-Path $stage 'README.md'
    if(Test-Path -LiteralPath $readme -PathType Leaf){Remove-Item -LiteralPath $readme}
    [IO.Directory]::Delete($folder.FullName)
    [IO.Directory]::Delete($folder.Parent.FullName)
}
