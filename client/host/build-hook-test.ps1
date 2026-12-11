#requires -Version 5.1
<#
    编译离线验证程序 build\hook-test.exe。
    不注入游戏、不需要 cs2.exe：只验证 hook_engine 的三个原语（特征码 / vtable / call-site）
    和 csgo_movement 的数值是否与 CS:GO 对得上。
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
$obj = Join-Path $out "hooktest"
New-Item -ItemType Directory -Force $obj | Out-Null

$sources = @(
    (Join-Path $root "src\hook_engine.cpp"),
    (Join-Path $root "src\cmd_source.cpp"),
    (Join-Path $root "src\engine_bob.cpp"),
    (Join-Path $root "src\csgo_movement.cpp"),
    (Join-Path $root "src\anim_hook.cpp"),
    (Join-Path $root "src\camera_hook.cpp"),
    (Join-Path $root "src\recoil_hook.cpp"),
    (Join-Path $root "src\prediction_hook.cpp"),
    (Join-Path $root "src\weapon_catalog.cpp"),
    (Join-Path $root "src\bone_pose.cpp"),
    (Join-Path $root "src\view_bob.cpp"),
    (Join-Path $root "src\aimpunch.cpp"),
    (Join-Path $root "src\telemetry.cpp"),
    (Join-Path $root "src\eye_offset.cpp"),
    (Join-Path $root "src\probe_scan.cpp"),
    (Join-Path $root "src\usercmd_probe.cpp"),
    (Join-Path $root "src\sig_build.cpp"),
    (Join-Path $root "src\mem.cpp"),
    (Join-Path $root "src\log.cpp"),
    (Join-Path $PSScriptRoot "hook-test.cpp")
)

& cl.exe /nologo /std:c++20 /utf-8 /EHsc /Od /MT /W3 $sources "/Fe:$out\hook-test.exe" "/Fo:$obj\" /link /SUBSYSTEM:CONSOLE user32.lib
if ($LASTEXITCODE -ne 0) { throw "hook-test 编译失败 (exit $LASTEXITCODE)" }
Write-Host "ok -> $out\hook-test.exe" -ForegroundColor Green
