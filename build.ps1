$ErrorActionPreference='Stop'
New-Item -ItemType Directory -Force .sdk,bin | Out-Null
foreach($p in 'microsoft.windows.sdk.cpp.x64','microsoft.windows.sdk.cpp'){
 $v='10.0.26100.9457'
 if(!(Test-Path ".sdk/$p.ready")){
 if(!(Test-Path ".sdk/$p.zip")){Invoke-WebRequest "https://api.nuget.org/v3-flatcontainer/$p/$v/$p.$v.nupkg" -OutFile ".sdk/$p.zip"}
 $hash=if($p.EndsWith('x64')){'52BD17C63D3B6D268F385C358F34D0EB595B9C1DEB3273855ABD2EC5C095D132'}else{'1C8B332ABBA402808880DDBA4D70E663F834DED44CF4771A2C191E9485E7CDCD'}
 if((Get-FileHash ".sdk/$p.zip").Hash -ne $hash){throw 'SDK hash mismatch'}
 tar.exe -xf ".sdk/$p.zip" -C .sdk
 if($LASTEXITCODE){throw 'SDK extraction failed'}
 New-Item ".sdk/$p.ready" -ItemType File | Out-Null
 }
}
if(!(Test-Path bin/PresentMon.exe)){Invoke-WebRequest https://github.com/GameTechDev/PresentMon/releases/download/v2.6.1/PresentMon-2.6.1-x64.exe -OutFile bin/PresentMon.exe}
if((Get-FileHash bin/PresentMon.exe).Hash -ne '809C339627136CB618B1C702A330045614D90BED42A9A4C74F0D817D8142845A'){throw 'Unexpected PresentMon hash'}
$vs=& "${env:ProgramFiles(x86)}\Microsoft Visual Studio\Installer\vswhere.exe" -latest -products '*' -requires Microsoft.VisualStudio.Component.VC.Tools.x86.x64 -property installationPath
$vc=(Get-ChildItem "$vs\VC\Tools\MSVC" -Directory | Sort-Object Name -Descending | Select-Object -First 1).FullName
$sdk="$PWD\.sdk\c"
$env:INCLUDE="$vc\include;"+(('cppwinrt','ucrt','um','shared','winrt' | ForEach-Object {"$sdk\Include\10.0.26100.0\$_"}) -join ';')
$env:LIB="$vc\lib\x64;$sdk\um\x64;$sdk\ucrt\x64"
& "$PSScriptRoot/icon.ps1"
& "$sdk\bin\10.0.26100.0\x64\rc.exe" /nologo /fo .sdk/Glide.res glide.rc
if($LASTEXITCODE){throw 'Icon resource build failed'}
& "$vc\bin\Hostx64\x64\cl.exe" /nologo /std:c++20 /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /Fo:bin\ /Fe:bin\Glide.exe glide.cpp .sdk/Glide.res /link /subsystem:windows windowsapp.lib d3d11.lib dxgi.lib d3dcompiler.lib dcomp.lib d2d1.lib dwrite.lib windowscodecs.lib winmm.lib avrt.lib powrprof.lib user32.lib gdi32.lib shell32.lib ole32.lib dwmapi.lib pdh.lib uuid.lib
if($LASTEXITCODE){throw 'Compile failed'}
& "$vc\bin\Hostx64\x64\cl.exe" /nologo /std:c++20 /EHsc /O2 /MT /utf-8 /DUNICODE /D_UNICODE /Fo:bin\ /Fe:bin\GlideLimiter.exe limiter.cpp /link user32.lib shell32.lib ole32.lib uuid.lib
if($LASTEXITCODE){throw 'Limiter build failed'}
