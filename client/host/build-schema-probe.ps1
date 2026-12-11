#requires -Version 5.1
<#
    编译离线适配工具 build\schema-probe.exe。
    不注入游戏、不需要 cs2.exe：对磁盘上的 client.dll 静态跑一遍 schema 字段解析，
    用来和 kProfiles 里真机标定过的偏移对照。schema 只作参考（同名不同类会解析错）。
#>
param([string]$OutDir = "")

$ErrorActionPreference = "Stop"
$root = Split-Path -Parent $PSScriptRoot   # client\

function Find-MsvcTools {
    foreach ($g in @("D:\VSBuildTools\VC\Tools\MSVC", "C:\VSBuildTools\VC\Tools\MSVC",
                     "$env:ProgramFiles\Microsoft Visual Studio\*\*\VC\Tools\MSVC",
                     "${env:ProgramFiles(x86)}\Microsoft Visual Studio\*\*\VC\Tools\MSVC")) {
        $hit = Get-ChildItem $g -Directory -ErrorAction SilentlyContinue |
            Where-Object { Test-Path (Join-Path $_.FullName "bin\Hostx64\x64\cl.exe") } |
            Sort-Object Name -Descending | Select-Object -First 1
        if ($hit) { return $hit.FullName }
    }
    return $null
}

function Find-Sdk {
    foreach ($base in @("${env:ProgramFiles(x86)}\Windows Kits\10", "$env:ProgramFiles\Windows Kits\10")) {
        $incRoot = Join-Path $base "Include"
        if (-not (Test-Path $incRoot)) { continue }
        $ver = Get-ChildItem $incRoot -Directory |
            Where-Object { Test-Path (Join-Path $base "Lib\$($_.Name)\ucrt\x64") } |
            Sort-Object Name -Descending | Select-Object -First 1
        if ($ver) { return @{ Include = Join-Path $incRoot $ver.Name; Lib = Join-Path $base "Lib\$($ver.Name)" } }
    }
    return $null
}

$msvc = Find-MsvcTools
$sdk = Find-Sdk
if (-not $msvc -or -not $sdk) { throw "找不到 MSVC / Windows SDK" }

$env:INCLUDE = @(
    (Join-Path $msvc "include"),
    (Join-Path $sdk.Include "ucrt"),
    (Join-Path $sdk.Include "shared"),
    (Join-Path $sdk.Include "um"),
    (Join-Path $sdk.Include "winrt"),
    (Join-Path $sdk.Include "cppwinrt")
) -join ';'
$env:LIB = @(
    (Join-Path $msvc "lib\x64"),
    (Join-Path $sdk.Lib "ucrt\x64"),
    (Join-Path $sdk.Lib "um\x64")
) -join ';'
$env:PATH = (Join-Path $msvc "bin\Hostx64\x64") + ';' + $env:PATH

$out = if ($OutDir) { $OutDir } else { Join-Path $root "build" }
New-Item -ItemType Directory -Force $out | Out-Null
$obj = Join-Path $out "schemeprobe"
New-Item -ItemType Directory -Force $obj | Out-Null

$sources = @(
    (Join-Path $root "src\schema_offsets.cpp"),
    (Join-Path $PSScriptRoot "schema-probe.cpp")
)

& cl.exe /nologo /std:c++20 /utf-8 /EHsc /O2 /MT /W4 $sources "/Fe:$out\schema-probe.exe" "/Fo:$obj\" /link /SUBSYSTEM:CONSOLE
if ($LASTEXITCODE -ne 0) { throw "schema-probe 编译失败 (exit $LASTEXITCODE)" }
Write-Host "ok -> $out\schema-probe.exe" -ForegroundColor Green