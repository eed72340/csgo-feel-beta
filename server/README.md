# 服务端插件 · CSGOFeel

CounterStrikeSharp 插件（net10.0，API 1.0.377）。定位是「配置中心」：保存每名玩家的手感参数，
在进服和出生时通过 `ExecuteClientCommand` 下发到客户端。

## 构建 / 部署

```powershell
# 在仓库根目录
.\build.ps1 -SkipGui
.\deploy-server.ps1
```

默认由脚本自动探测 CS2 安装位置，也可以手动指定：

```powershell
.\deploy-server.ps1 -Cs2Path "D:\Steam\steamapps\common\Counter-Strike Global Offensive"
```

卸载：`.\deploy-server.ps1 -Undeploy`。

## 玩家指令

聊天框输入（`!` 前缀，命中后不广播）：

| 指令 | 说明 |
| --- | --- |
| `!csgo` / `!feel` | 查看总开关 / 预设 / 切枪 / 晃动全部状态；带参数时切换总开关 |
| `!qieqiang 0\|1\|toggle` | 切枪手感开关（不写参数则取反） |
| `!preset csgo\|pro\|cs2\|video\|off` | 切换预设 |
| `!feel preset\|diag\|test\|bob\|qieqiang\|shangyang\|recoil\|reset` | 统一手感入口 |
| `!feel test` | 开始 / 结束 30 秒实测；逐次回显引擎 deploy 剩余、本地→服务端延迟、实际曲线与幅度，结束时给出 ini 建议行 |
| `!feel test now` | 只看实时 offset / bob 分量 / 速度与服务端武器状态 |
| `!shangyang 0\|1` / `toggle` | `cs_go_shangyang` 枪口上扬 |
| `!bob 0\|1` / `toggle` | `cl_bob` 手臂晃动 |
| `!csgocfg` | 重新下发当前配置 |

控制台（`css_` 开头的为控制台指令）：

| 指令 | 说明 |
| --- | --- |
| `css_csgo` | 查看当前配置 |
| `csgo_feel 0\|1\|toggle` | CS:GO 手感总开关 |
| `csgo_qieqiang 0\|1\|toggle` | 切枪手感开关 |
| `css_preset` / `css_shangyang` / `css_bob` / `css_csgocfg` | 同聊天版 |
| `css_feel` | 统一手感入口，等同 `!feel` |
| `css_bob_lower_amt` / `css_bobamt_lat` / `css_bobamt_vert` / `css_bobcycle` / `css_bobup` / `css_bob_params` | cl_bob 全指令查询/设置 |

## F8 提示

玩家连入后插件尝试下发 `bind F8 "say !csgo toggle"`，按 F8 时聊天框回显 `CSGO 手感 开/关`。
CS2 不保证服务端下发的 bind 生效；装了客户端 DLL 的机器由 DLL 本地轮询 F8，
不依赖这条 bind。仍可用控制台 `csgo_feel` / `css_feel` 或聊天 `!feel 0|1` 切换。

## 切枪手感

服务端只统计本机玩家的真实 `EventItemEquip`，通过遥测 `switchSeq` 给客户端做回执；
CS2 的起枪 / 换弹 / 开火时间完全保持原生，插件不再改写 `m_flNextPrimaryAttack`。
客户端动画由本地 active weapon handle 变化先触发，服务端事件只做确认与拾取兜底。


## 预设

| 预设 | 含义 |
| --- | --- |
| `csgo` | CS:GO 默认（lower 21 / lat 0.33 / vert 0.14 / cycle 0.98） |
| `pro` | 职业哥静音晃动（lower 5 / lat 0.1 / vert 0.1） |
| `cs2` | CS2 原生（`cl_usenewbob 1`） |
| `video` | 视频 BV1zZJZ67ELZ 控制台实测组合（20 / .2 / .2 / .98 / .5） |
| `off` | 全部关闭 |

## 下发内容

`BuildCommands()` 按顺序下发：

```
cl_bob / cl_usenewbob / cl_bob_lower_amt / cl_bobamt_lat / cl_bobamt_vert / cl_bobcycle
cl_bobup / cl_bob_params
cl_viewmodel_shift_left_amt / cl_viewmodel_shift_right_amt
viewmodel_recoil / view_punch_decay / cs_go_shangyang / viewmodel_recoil_scale
```

## 注意

- 当前 CS2 客户端已删除 `cl_bob*`、`viewmodel_recoil` 等 convar，原生客户端会**静默忽略**这些指令；
  只有装了客户端插件的机器才会真正改变手感。`view_punch_decay` 在 CS2 中仍然有效。
- 部分线上服务器会拦截服务器 → 客户端指令，`PushToClient()` 已 try/catch，失败只写一次控制台日志，不刷屏。
- 玩家数据存 `plugins\CSGOFeel\players.json`（按 SteamID 索引）。
- 切枪手感只动枪模动画：`csgo_qieqiang` / `!feel qieqiang` 是开关；
  客户端在线时 `csgo_qieqiang amt/time` 通过遥测直接覆盖幅度与时长；
  没有覆盖时用 `csgo_feel.ini` 的 `switch_amount_*` / `switch_duration_*`，
  再没有就用内置逐武器实测基准（本地 legacy 模型 `ACT_VM_DRAW` 的帧数/fps）。
  起枪后可开火的时间保持 CS2 原生，插件不再改写。
- `!csgo 0|1` / `!bob ...` / `!shangyang` 改的是 `players.json`，每 tick 随遥测下发；
  装了客户端 DLL 的机器会真正跟随（enabled / bob / animFlags / cl_bob 参数）。

## 测量模式（`!feel test`）

- 服务端侧：每次真实换枪记录引擎给出的 `deployRemaining` / `cycleTime` / 武器分类 / 动画类名哈希；
  即使客户端没注入也能记录这一半。
- 客户端侧：经 192 字节共享内存（偏移 80..159）回传「本地起枪 → 服务端 switchSeq 回执」延迟、
  实际曲线时长与幅度、当前 `viewmodel_offset_z/x`、bob / 下沉 / 上扬分量、水平速度。
- 30 秒自动结束，或再发一次 `!feel test` 手动结束；结束时按武器类别给出
  `switch_duration_<类>=...` 的建议行，可直接粘回 `csgo_feel.ini`。
- 只读、只影响视觉：不改射速、弹道、移动速度，也不写 `NextPrimaryAttackTick`。

## 代码结构

`CSGOFeelPlugin` 为 partial class，按职责拆文件，所有文件仍编进同一个 `CSGOFeel.dll`：

- `CSGOFeelPlugin.cs`：生命周期、聊天入口、下发与 JSON 持久化
- `FeelModel.cs`：`PlayerPrefs` + `FromPreset()`
- `FeelWeapon.cs`：只读武器分类 / 空仓 / 换弹 / deploy 剩余 / 射速 / 动画类名（不改 gameplay）
- `FeelCommand.cs`：统一 `!feel` / `css_feel` 入口
- `FeelTest.cs`：`!feel test` 测量会话、服务端记录与回传汇总
- `BobFullCommands.cs`：cl_bob 全指令族
- `FeelTelemetry.cs`：192 字节 v5 遥测
- `AimPunchTap.cs`：引擎真实后坐角读取
- `FeelLink.cs` / `FeelLog.cs`：192 字节控制通道（含 80 字节测量回传块）与日志

出生当帧即 `PushToClient`，150ms 后补一次；`EventWeaponFire` 维护 `fireSeq` / `fireTick` / 连发计数。
