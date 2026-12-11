# Bot 插件（BotController / BotHider / BotVision）不生效：根因与恢复

## 现象

- 游戏能正常进图，插件 DLL 与 `.vdf` 文件都还在；
- 但 bot 仍显示 `[电脑玩家]` 前缀，BotHider 的 `identity_mode: "player"` 没起作用；
- `game\csgo\addons\<插件>\logs\` 不再写当天日志（最后一次是 2026-11-28 14:14）；
- 进程模块表里只有 `tier0.dll`，没有 `metamod.2.cs2.dll` / `BotHider.dll`。

## 根因

三个插件都由 **Metamod:Source** 加载。CS2 在 **2026-12-09** 更新时同时改了两处：

| 变化 | 影响 |
| --- | --- |
| `game\csgo\gameinfo.gi` 被重写，`AddonRoot` 变为 `csgo_addons` | 旧 addon 路径的加载时机会变 |
| `game\bin\win64\engine2.dll` 等被换新（12-09） | Metamod 的 detour 目标偏移全部失效 |

证据链：

1. `metamod-fatal.log` 最后一条是 **11-24**，之后连「requires -insecure」的报错都不再写 ——
   说明 `metamod.vdf` 的 `Plugin` 段根本没被执行，不是参数问题；
2. `metamod.2.cs2.dll` 原为 11-28 版，早于 12-09 的引擎；
3. `game\csgo\metamod.vdf` 原本**缺失**（Metamod 唯一的客户端引导文件）。

另外要注意：**Metamod 只认 `-insecure`（或 `-dedicated`）**。
不带这两个参数时，它会在 `metamod-fatal.log` 里写一行并拒绝加载 —— 这本身是正常行为。

## 恢复步骤

1. 升级 Metamod 本体到不早于 CS2 更新日期的版本：

   ```powershell
   # 官方索引，取最新 git-XXXX-windows.zip
   # https://mms.alliedmods.net/mmsdrop/2.0/
   # 解压后覆盖：
   #   addons\metamod\bin\  -> game\csgo\addons\metamod\bin\
   #   addons\metamod.vdf   -> game\csgo\addons\metamod.vdf
   #   addons\metamod_x64.vdf -> game\csgo\addons\metamod_x64.vdf
   ```

2. 补齐客户端引导文件（脚本 `-Fix` 会自动做）：

   ```powershell
   .\tools\check-metamod.ps1          # 先看诊断
   .\tools\check-metamod.ps1 -Fix     # 自动补 game\csgo\metamod.vdf
   ```

   引导内容必须是 64 位路径：

   ```
   "Plugin"
   {
       "file"  "addons/metamod/bin/win64/server"
   }
   ```

3. 用 `-insecure` 启动（Steam 启动选项里加，或直接命令行）：

   ```
   cs2.exe -insecure -console +map de_dust2 +sv_lan 1
   ```

   注意：CS2 会自己追加 `-perfectworld`，这是正常的，不影响 Metamod。

## 验证

启动后确认三件事，缺一不可：

1. **进程模块**里有 `metamod.2.cs2.dll`、`BotHider.dll`：
   ```powershell
   (Get-Process cs2).Modules | Where-Object { $_.ModuleName -match 'metamod|Bot' } | Select ModuleName
   ```
2. `game\csgo\addons\BotHider\logs\BotHider_<今天>.log` 出现并有 `Loaded v...`；
3. 进图后 bot 不再显示 `[电脑玩家]`（BotHider 会改成假名 + 真人头像 + 假延迟）。

## 排查顺序（不要跳）

| 顺序 | 检查 | 不符时的结论 |
| --- | --- | --- |
| 1 | 启动参数是否含 `-insecure` | 没有 → Metamod 主动拒绝加载（fatal 日志会有记录） |
| 2 | `game\csgo\metamod.vdf` 是否存在且指向 `win64/server` | 缺失 → 引导不存在，Metamod 不会启动 |
| 3 | `metamod.2.cs2.dll` 时间是否 ≥ `engine2.dll` | 更旧 → 版本落后于 CS2，必须升级 |
| 4 | 进程里是否出现 metamod 模块 | 没出现 → 看 `metamod-fatal.log` 最后一行 |
| 5 | 插件 `.vdf` 是否在 `addons\metamod\` 下 | 缺失 → 该插件不会被加载 |

`tools\check-metamod.ps1` 会把 1–3 和 5 一次性检查完并给出结论。

## 已知环境坑

- 这台机器上出现过**僵尸 `cs2` 进程**（0 MB、`Access denied`、`Stop-Process` 杀不掉）。
  它会拦住新实例加载 `client.dll`。处理办法：任务管理器结束，或重启系统。
- Steam 的 `-applaunch` 在此环境下偶尔起不来，建议直接用 Steam 启动选项加 `-insecure`
  再从库里启动。
