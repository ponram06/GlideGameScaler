# Only this small adapter requests elevation. Glide and the game stay unelevated.
param([Parameter(Mandatory)][int]$OwnerId)
$ErrorActionPreference='Stop'
$tool=Join-Path $PSScriptRoot 'GlideLimiter.exe'
$rtss=Join-Path ${env:ProgramFiles(x86)} 'RivaTuner Statistics Server'
foreach($file in 'RTSS.exe','RTSSHooks64.dll'){
 if((Get-AuthenticodeSignature (Join-Path $rtss $file)).Status -ne 'Valid'){throw 'RTSS signature verification failed.'}
}
Start-Process -FilePath $tool -ArgumentList "$OwnerId" -WorkingDirectory $PSScriptRoot -WindowStyle Hidden -Verb RunAs
