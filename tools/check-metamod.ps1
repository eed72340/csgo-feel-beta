#requires -Version 5.1
<#
    诊断并修复「Metamod 插件（BotController / BotHider / BotVision）未生效」。

    CS2 每次大更新会做两件事，都会让 Metamod 静默失效：
      1. 用官方版覆盖 game\bin\win64\tier0.dll（Metamod 的加载点被还原）；
      2. 重写 game\csgo\gameinfo.gi（AddonRoot 变成 csgo_addons）。
    表现：游戏能进、插件 DLL 文件都在，但进程里没有 metamod 模块，
    addons\<插件>\logs\ 不再写当天日志，bot 仍显示 [电脑玩家]。

    本脚本只做「检查 + 修复 addons 侧」，不联网下载 Metamod：
      - 检查引导文件 game\csgo\metamod.vdf 是否存在、是否指向 win64 的 server；
      - 检查 addons\metamod\bin\win64\server.dll 与 metamod.2.cs2.dll 是否在位；
      - 检查每个插件的 .vdf 是否登记；
      - 用 metamod-fatal.log 与插件日志时间判断「最后一次成功加载」。
    需要升级 Metamod 本体时，脚本会打印官方下载地址并说明装法。

    用法：
      .\check-metamod.ps1
      .\check-metamod.ps1 -Fix          # 自动补齐引导文件（不下载）
      .\check-metamod.ps1 -Cs2Path "E:\SteamLibrary\steamapps\common\Counter-Strike Global Offensive"
#>
param(
    [string]$Cs2Path = "E:\SteamLibrary\steamapps\common\Counter-Strike Global Offensive",
    [switch]$Fix
)

$ErrorActionPreference = "Stop"

function Step($t) { Write-Host ""; Write-Host "==> $t" -ForegroundColor Cyan }
function Ok($t)   { Write-Host "    [ok]   $t" -ForegroundColor Green }
function Bad($t)  { Write-Host "    [fail] $t" -ForegroundColor Red }
function Note($t) { Write-Host "           $t" -ForegroundColor DarkGray }

if (-not (Test-Path -LiteralPath $Cs2Path)) { throw "找不到 CS2 根目录：$Cs2Path" }
$game  = Join-Path $Cs2Path "game"
$csgo  = Join-Path $game "csgo"
$mm    = Join-Path $csgo "addons\metamod"
$mmBin = Join-Path $mm "bin\win64"
$boot  = Join-Path $csgo "metamod.vdf"
$mmp   = Join-Path $mm "metaplugins.ini"

Write-Host "CS2: $Cs2Path" -ForegroundColor White

# ---------------------------------------------------------------- 1. 引擎侧证据
Step "引擎与 Metamod 时间戳（版本错配的直接线索）"
$engine  = Join-Path $game "bin\win64\engine2.dll"
$tier0   = Join-Path $game "bin\win64\tier0.dll"
if (Test-Path $engine) { Note ("engine2.dll  " + (Get-Item $engine).LastWriteTime.ToString("yyyy-MM-dd HH:mm")) }
if (Test-Path $tier0)  { Note ("tier0.dll    " + (Get-Item $tier0).LastWriteTime.ToString("yyyy-MM-dd HH:mm")) }
if (Test-Path $mmBin)  { Note ("metamod.2.cs2.dll " + (Get-Item (Join-Path $mmBin "metamod.2.cs2.dll")).LastWriteTime.ToString("yyyy-MM-dd HH:mm")) }
Note "CS2 更新会用官方 tier0.dll 覆盖 Metamod 的加载点；metamod 比 engine2 旧通常意味着已被顶掉。"

$stamp = Join-Path $game "bin\win64\metamod-fatal.log"
if (Test-Path $stamp) {
    $last = Get-Content $stamp -Tail 3 -ErrorAction SilentlyContinue
    if ($last) { Note "metamod-fatal.log 最后几行："; $last | ForEach-Object { Note "  $_" } }
}

# ---------------------------------------------------------------- 2. 引导文件
Step "引导文件 csgo\metamod.vdf"
if (Test-Path $boot) {
    $text = Get-Content $boot -Raw
    if ($text -match 'addons/metamod/bin/win64/server') { Ok "存在且指向 win64/server" }
    elseif ($text -match 'addons/metamod/bin/server')  { Bad "指向 32 位 server（CS2 是纯 64 位，需 win64）" }
    else { Bad "内容不认识：$($text.Trim())" }
} else {
    Bad "缺失 —— Metamod 不会被加载"
    if ($Fix) {
        $src = Join-Path $csgo "addons\metamod_x64.vdf"
        if (-not (Test-Path $src)) { throw "缺少 $src，无法自动补齐" }
        Copy-Item $src $boot -Force
        Ok "已从 addons\metamod_x64.vdf 补一份到 csgo\metamod.vdf"
    } else { Note "加 -Fix 可自动补齐" }
}

# ---------------------------------------------------------------- 3. Metamod 本体
Step "Metamod 二进制"
foreach ($f in @("server.dll", "metamod.2.cs2.dll")) {
    $p = Join-Path $mmBin $f
    if (Test-Path $p) { Ok ("{0}  {1:N0} 字节" -f $f, (Get-Item $p).Length) }
    else { Bad "缺少 $f" }
}

# ---------------------------------------------------------------- 4. 插件登记
Step "插件 .vdf 登记"
$plugins = @("BotController", "BotHider", "BotVision", "RayTrace", "counterstrikesharp")
foreach ($name in $plugins) {
    $vdf = Join-Path $mm "$name.vdf"
    $dll = Join-Path $csgo "addons\$name\bin\win64\$name.dll"
    if (Test-Path $vdf) {
        if (Test-Path $dll) { Ok "$name：vdf + dll 都在" }
        else { Bad "$name：有 vdf 但缺少 $dll" }
    } else { Note "$name：未登记（如果不需要可忽略）" }
}

# ---------------------------------------------------------------- 5. 日志时间
Step "插件最后一次成功加载"
foreach ($name in @("BotController", "BotHider", "BotVision")) {
    $dir = Join-Path $csgo "addons\$name\logs"
    if (-not (Test-Path $dir)) { Note "$name：没有 logs 目录"; continue }
    $last = Get-ChildItem $dir -Filter *.log -ErrorAction SilentlyContinue |
            Sort-Object LastWriteTime -Descending | Select-Object -First 1
    if ($last) { Note ("{0,-14} {1}" -f $name, $last.LastWriteTime.ToString("yyyy-MM-dd HH:mm")) }
    else { Note "$name：无日志" }
}

# ---------------------------------------------------------------- 6. 结论
Step "结论"
$engineTime = if (Test-Path $engine) { (Get-Item $engine).LastWriteTime } else { $null }
$mmTime     = if (Test-Path (Join-Path $mmBin "metamod.2.cs2.dll")) { (Get-Item (Join-Path $mmBin "metamod.2.cs2.dll")).LastWriteTime } else { $null }

if ($engineTime -and $mmTime -and $mmTime -lt $engineTime) {
    Bad "Metamod 比 CS2 引擎旧：需要升级 Metamod 再试"
    Note "官方下载（选最新 git-XXXX-windows.zip）：https://mms.alliedmods.net/mmsdrop/2.0/"
    Note "装法：解压后把 addons\metamod\bin 覆盖到 game\csgo\addons\metamod\bin，"
    Note "      再把 addons\metamod.vdf / metamod_x64.vdf 覆盖到 game\csgo\addons\，"
    Note "      最后确保 game\csgo\metamod.vdf 指向 win64\server（本脚本 -Fix 会做）。"
} else {
    Ok "时间戳未见错配；若插件仍不加载，请看进程模块与 metamod-fatal.log"
}

Write-Host ""
Write-Host "验证方法：带 -insecure 启动后，" -ForegroundColor Yellow
Write-Host "  1) 进程模块里应出现 metamod.2.cs2.dll / BotHider.dll；" -ForegroundColor Yellow
Write-Host "  2) addons\<插件>\logs\ 会写当天日志；" -ForegroundColor Yellow
Write-Host "  3) bot 不再显示 [电脑玩家] 前缀。" -ForegroundColor Yellow
Write-Host ""
Write-Host "注意：Metamod 只认 -insecure（或 -dedicated），普通在线启动不会加载。" -ForegroundColor DarkGray