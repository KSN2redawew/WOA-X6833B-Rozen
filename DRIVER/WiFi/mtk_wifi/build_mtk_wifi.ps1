$ErrorActionPreference = "Stop"

$KitRoot = "C:\ewdk_mnt\Program Files\Windows Kits\10"
if (-not (Test-Path "$KitRoot\Include\10.0.26100.0\km\ntddk.h")) { throw "EWDK not mounted at C:\ewdk_mnt" }

$ClExe = Get-ChildItem "C:\ewdk_mnt\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC" -Recurse -Filter "cl.exe" -ErrorAction SilentlyContinue |
    Where-Object { $_.FullName -match "Hostx64\\arm64" } | Select-Object -First 1
if (-not $ClExe) { throw "MSVC ARM64 cl.exe not found" }

$BinDir   = Split-Path $ClExe.FullName -Parent
$LinkExe  = Join-Path $BinDir "link.exe"
$IncBase  = "$KitRoot\Include\10.0.26100.0"
$WdfInc   = "$KitRoot\Include\wdf\kmdf\1.33"
$LibBase  = "$KitRoot\Lib\10.0.26100.0"
$WdfLib   = "$KitRoot\Lib\wdf\kmdf\arm64\1.33"
$Inf2Cat  = "$KitRoot\bin\10.0.26100.0\x86\inf2cat.exe"
$SignTool = "$KitRoot\bin\10.0.26100.0\x64\signtool.exe"

$OutDir = Join-Path $PSScriptRoot "out_arm64"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

& $ClExe.FullName /nologo /c /kernel /Zi /W3 /WX /Oi /Os /D_ARM64_ /DARM64 /D_WIN64 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33 `
    "/I$IncBase\km" "/I$IncBase\shared" "/I$IncBase\km\crt" "/I$WdfInc" `
    "/Fo$OutDir\MtkWifiBringup.obj" (Join-Path $PSScriptRoot "MtkWifiBringup.c")
if ($LASTEXITCODE -ne 0) { throw "cl.exe failed" }

& $LinkExe /NOLOGO /DRIVER /ENTRY:FxDriverEntry /SUBSYSTEM:NATIVE /MACHINE:ARM64 /NODEFAULTLIB /INTEGRITYCHECK /RELEASE `
    "/OUT:$OutDir\MtkWifiBringup.sys" "$OutDir\MtkWifiBringup.obj" `
    "$LibBase\km\arm64\ntoskrnl.lib" "$LibBase\km\arm64\hal.lib" "$LibBase\km\arm64\wmilib.lib" `
    "$WdfLib\WdfLdr.lib" "$WdfLib\WdfDriverEntry.lib" "$LibBase\km\arm64\BufferOverflowFastFailK.lib" "$LibBase\um\arm64\arm64rt.lib"
if ($LASTEXITCODE -ne 0) { throw "link.exe failed" }

Copy-Item (Join-Path $PSScriptRoot "MtkWifiBringup.inf") $OutDir -Force
& $Inf2Cat "/driver:$OutDir" "/os:10_VB_ARM64"
if ($LASTEXITCODE -ne 0) { throw "inf2cat failed" }
if (Test-Path "$OutDir\mtkwifibringup.cat") { Move-Item "$OutDir\mtkwifibringup.cat" "$OutDir\MtkWifiBringup.cat" -Force }

& $SignTool sign /v /fd SHA256 /s My /n "KSN-WOA-Test" "$OutDir\MtkWifiBringup.sys" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "signtool sys failed" }
& $SignTool sign /v /fd SHA256 /s My /n "KSN-WOA-Test" "$OutDir\MtkWifiBringup.cat" | Out-Null
if ($LASTEXITCODE -ne 0) { throw "signtool cat failed" }

Write-Host "DONE: $OutDir\MtkWifiBringup.sys + MtkWifiBringup.cat signed!" -ForegroundColor Green
