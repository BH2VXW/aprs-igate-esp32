<#
Build and run the firmware's codec self test on the PC.

The ax25.cpp / afsk.cpp / aprs_is.cpp / selftest.cpp sources are compiled
UNCHANGED -- only the Arduino API is replaced by tools/host/host_shim.h.
That makes this a real test of the code that runs on the radio.

Usage:  powershell -ExecutionPolicy Bypass -File tools/host/run_selftest.ps1
#>
$ErrorActionPreference = 'Stop'
$root = Split-Path -Parent (Split-Path -Parent $PSScriptRoot)
Set-Location $root

$vcRoot = "C:\Program Files\Microsoft Visual Studio\18\Community\VC"
if (-not (Test-Path $vcRoot)) {
    Write-Host "Visual Studio not found at $vcRoot" -ForegroundColor Red
    exit 1
}
$msvc = Get-ChildItem "$vcRoot\Tools\MSVC" -Directory | Select-Object -First 1
$sdkName = (Get-ChildItem "C:\Program Files (x86)\Windows Kits\10\Include" -Directory |
            Sort-Object Name -Descending | Select-Object -First 1).Name
$sdkInc = "C:\Program Files (x86)\Windows Kits\10\Include\$sdkName"
$sdkLib = "C:\Program Files (x86)\Windows Kits\10\Lib\$sdkName"

$env:INCLUDE = @(
    "$($msvc.FullName)\include",
    "$sdkInc\ucrt",
    "$sdkInc\shared",
    "$sdkInc\um",
    "$sdkInc\winrt"
) -join ';'
$env:LIB = @(
    "$($msvc.FullName)\lib\x64",
    "$sdkLib\ucrt\x64",
    "$sdkLib\um\x64"
) -join ';'

$cl = "$($msvc.FullName)\bin\Hostx64\x64\cl.exe"
$sources = @(
    'tools\host\host_main.cpp',
    'tools\host\host_shim.cpp',
    'src\ax25.cpp',
    'src\afsk.cpp',
    'src\aprs_is.cpp',
    'src\position.cpp',
    'src\profiles.cpp',
    'src\webform.cpp',
    'src\webui.cpp',
    'src\selftest.cpp'
)

# keep the intermediate .obj files out of the project root
$buildDir = 'tools\host\build'
if (-not (Test-Path $buildDir)) { New-Item -ItemType Directory -Path $buildDir | Out-Null }

Write-Host "--- compiling host self test ---" -ForegroundColor Cyan
# /utf-8 is required: the sources contain Chinese text and MSVC would
# otherwise read them in the system code page.
& $cl /nologo /EHsc /std:c++17 /O2 /utf-8 /DHOST_BUILD /Iinclude /Itools/host `
    "/Fo$buildDir\\" "/Fe$buildDir\host_selftest.exe" $sources
if ($LASTEXITCODE -ne 0) {
    Write-Host "compilation failed" -ForegroundColor Red
    exit 1
}

Write-Host ""
Write-Host "--- running host self test ---" -ForegroundColor Cyan
& "$buildDir\host_selftest.exe"
exit $LASTEXITCODE
