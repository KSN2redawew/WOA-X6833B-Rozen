$ErrorActionPreference = "Stop"

$KitRoots = @(
    "C:\ewdk_mnt\Program Files\Windows Kits\10",
    "K:\Program Files\Windows Kits\10",
    "C:\Program Files (x86)\Windows Kits\10"
)
$KitRoot = $KitRoots | Where-Object { Test-Path "$_\Include\10.0.26100.0\km\ntddk.h" } | Select-Object -First 1
if (-not $KitRoot) { throw "Windows Kits 10 (10.0.26100.0) not found." }

$VsRoots = @(
    "C:\ewdk_mnt\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC",
    "K:\Program Files\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC",
    "C:\Program Files (x86)\Microsoft Visual Studio\2022\BuildTools\VC\Tools\MSVC"
)
$ClExe = $VsRoots | ForEach-Object {
    Get-ChildItem $_ -Recurse -Filter "cl.exe" -ErrorAction SilentlyContinue | Where-Object { $_.FullName -match "Hostx64\\arm64" }
} | Select-Object -First 1
if (-not $ClExe) { throw "MSVC ARM64 cl.exe (Hostx64\arm64) not found." }

$BinDir = Split-Path $ClExe.FullName -Parent
$LinkExe = Join-Path $BinDir "link.exe"
$IncBase = "$KitRoot\Include\10.0.26100.0"
$WdfInc  = "$KitRoot\Include\wdf\kmdf\1.33"
$LibBase = "$KitRoot\Lib\10.0.26100.0"
$WdfLib  = "$KitRoot\Lib\wdf\kmdf\arm64\1.33"

$OutDir = Join-Path $PSScriptRoot "out_arm64"
New-Item -ItemType Directory -Force -Path $OutDir | Out-Null

& $ClExe.FullName /c /kernel /Zi /W3 /WX /Oi /Os /D_ARM64_ /DARM64 /D_WIN64 /DKMDF_VERSION_MAJOR=1 /DKMDF_VERSION_MINOR=33 `
    "/I$IncBase\km" "/I$IncBase\shared" "/I$IncBase\km\crt" "/I$WdfInc" `
    "/Fo$OutDir\Nvt36672e.obj" (Join-Path $PSScriptRoot "Nvt36672e.c")
if ($LASTEXITCODE -ne 0) { throw "cl.exe failed: $LASTEXITCODE" }

& $LinkExe /DRIVER /ENTRY:FxDriverEntry /SUBSYSTEM:NATIVE /MACHINE:ARM64 /NODEFAULTLIB /INTEGRITYCHECK `
    "/OUT:$OutDir\Nvt36672e.sys" `
    "$OutDir\Nvt36672e.obj" `
    "$LibBase\km\arm64\ntoskrnl.lib" "$LibBase\km\arm64\hal.lib" "$LibBase\km\arm64\wmilib.lib" `
    "$LibBase\km\arm64\vhfkm.lib" "$WdfLib\WdfLdr.lib" "$WdfLib\WdfDriverEntry.lib" "$LibBase\km\arm64\BufferOverflowFastFailK.lib" "$LibBase\um\arm64\arm64rt.lib"
if ($LASTEXITCODE -ne 0) { throw "link.exe failed: $LASTEXITCODE" }

Copy-Item (Join-Path $PSScriptRoot "Nvt36672e.inf") $OutDir -Force

$Inf2Cat = "$KitRoot\bin\10.0.26100.0\x86\inf2cat.exe"
$SignTool = "$KitRoot\bin\10.0.26100.0\x64\signtool.exe"
& $Inf2Cat "/driver:$OutDir" "/os:10_VB_ARM64"
if ($LASTEXITCODE -ne 0) { throw "inf2cat.exe failed: $LASTEXITCODE" }

$Cert = Get-ChildItem Cert:\CurrentUser\My | Where-Object { $_.Subject -eq "CN=KSN-WOA-Test" } | Select-Object -First 1
if (-not $Cert) {
    $Cert = New-SelfSignedCertificate -Type CodeSigningCert -Subject "CN=KSN-WOA-Test" -CertStoreLocation "Cert:\CurrentUser\My"
}
Export-Certificate -Cert $Cert -FilePath (Join-Path $OutDir "ksn_woa_test.cer") -Force | Out-Null

& $SignTool sign /v /fd SHA256 /s My /n "KSN-WOA-Test" (Join-Path $OutDir "Nvt36672e.sys")
if ($LASTEXITCODE -ne 0) { throw "signtool sys failed: $LASTEXITCODE" }
& $SignTool sign /v /fd SHA256 /s My /n "KSN-WOA-Test" (Join-Path $OutDir "Nvt36672e.cat")
if ($LASTEXITCODE -ne 0) { throw "signtool cat failed: $LASTEXITCODE" }
Write-Host "DONE: $OutDir\Nvt36672e.sys + Nvt36672e.cat + ksn_woa_test.cer"
