# Explicit, reversible graphics configuration for the Windows version of Uncharted 4.
[CmdletBinding(SupportsShouldProcess)]
param(
 [Parameter(Mandatory)][string]$GameFolder,
 [ValidateSet('Apply','Restore','Clarity','Smooth','RestoreVisuals','Pace30','RestorePacing')][string]$Action='Apply'
)
$ErrorActionPreference='Stop'
$root=(Get-Item -LiteralPath $GameFolder).FullName
if(!(Test-Path -LiteralPath (Join-Path $root 'u4.exe') -PathType Leaf)){throw 'Select the folder containing u4.exe.'}
if(Get-Process -Name 'u4','u4-l','tll','tll-l' -ErrorAction SilentlyContinue){throw 'Close the game before changing graphics settings.'}
$path=Join-Path $root 'Uncharted4_data\screeninfo.cfg'
$file=Get-Item -LiteralPath $path
if($file.Length -gt 65536 -or $file.Attributes -band [IO.FileAttributes]::ReparsePoint){throw 'Unexpected graphics file.'}
$bytes=[IO.File]::ReadAllBytes($path)
if($bytes.Where({$_ -gt 127 -or $_ -eq 0},'First').Count){throw 'Expected plain ASCII settings. Nothing changed.'}
$text=[Text.Encoding]::ASCII.GetString($bytes)
$values=[ordered]@{
 AdvDisplayPreset=4
 AdvDisplayTextureQuality=0
 AdvDisplayModelQuality=0
 AdvDisplayShadows=0
 AdvDisplayReflections=0
 AdvDisplayAmbientOcclusion=0
}
$backup=$path+'.glide-original'
$visuals=$Action -in 'Clarity','Smooth','RestoreVisuals'
if($visuals){
 $backup=$path+'.glide-visuals'
 # Compare two adjacent render steps without changing unrelated game preferences.
 $detail=$Action -eq 'Clarity'
 $values=[ordered]@{
  Brightness='60.000000'
  VSync=1
  RenderScaleMenuValue=$(if($detail){'4.000000'}else{'3.000000'})
  RenderScaleUserValue=$(if($detail){'4.000000'}else{'3.000000'})
  PostResizeResolutionScalar=$(if($detail){'0.800000'}else{'0.700000'})
 }
 if($Action -ne 'RestoreVisuals' -and
     ($text -notmatch '(?m)^FSR2=0\r?$' -or $text -notmatch '(?m)^DLSS=0\r?$' -or
      $text -notmatch '(?m)^HDRRendering=0\r?$')){throw 'These presets require SDR, FSR 2 off and DLSS off.'}
}
$pacing=$Action -in 'Pace30','RestorePacing'
if($pacing){
 $backup=$path+'.glide-pacing'
 if($text -notmatch '(?m)^FPSLimit=[01]\r?$'){throw 'Unrecognized FPS limit. No changes written.'}
 $values=[ordered]@{FPSLimit=1}
}
$restore=$Action -in 'Restore','RestoreVisuals','RestorePacing'
if($restore){
 if(!(Test-Path -LiteralPath $backup -PathType Leaf)){throw 'Original configuration unavailable.'}
 $original=[IO.File]::ReadAllText($backup)
}
foreach($key in @($values.Keys)){
 $number=if($visuals -and $key -ne 'VSync'){'\d+(?:\.\d+)?'}else{'\d+'}
 $pattern='(?m)^'+$key+'=('+ $number +')(?=\r?$)'
 if([regex]::Matches($text,$pattern).Count -ne 1){throw "Missing or repeated $key. No changes written."}
 if($restore){
  $saved=[regex]::Matches($original,$pattern)
  if($saved.Count -ne 1){throw "Invalid backup entry for $key."}
  $values[$key]=$saved[0].Groups[1].Value
 }
 $text=[regex]::Replace($text,$pattern,"$key=$($values[$key])")
}
if($text -ceq [Text.Encoding]::ASCII.GetString($bytes)){Write-Output 'Settings already match.';return}
if(!$PSCmdlet.ShouldProcess($path,"$Action graphics settings")){return}
$tmp=$path+'.'+[guid]::NewGuid().ToString()+'.tmp'
try{
 [IO.File]::WriteAllText($tmp,$text,[Text.Encoding]::ASCII)
 if((Get-Item -LiteralPath $path).LastWriteTimeUtc -ne $file.LastWriteTimeUtc){throw 'Settings changed while reading.'}
 if(!(Test-Path -LiteralPath $backup)){[IO.File]::Copy($path,$backup,$false)}
 $previous=$tmp+'.previous'
 [IO.File]::Replace($tmp,$path,$previous)
 if((Get-FileHash -LiteralPath $path).Hash -eq (Get-FileHash -LiteralPath $previous).Hash){throw "No change detected. Previous copy at $previous"}
 Remove-Item -LiteralPath $previous
 Write-Output "$Action completed. Original saved at $backup"
}finally{
 if(Test-Path -LiteralPath $tmp){Remove-Item -LiteralPath $tmp}
}
