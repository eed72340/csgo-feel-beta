# CS:GO Feel v0.2.1 — 引擎层重构测试版

这一版是**重构后的测试版**：不加手感参数，只解决两件事——把「本地状态直读」从写死的 RVA
变成可验证的链路，并把这轮重构的结论固化成一条命令就能跑完的离线回归。
仓库只保留源码，二进制不入库（见 `.gitignore`），发行版附件另行构建。

## 这一版是干什么的

- **按 build 标定 + 运行期自证**：`client/src/game_state.cpp` 的 `kProfiles` 记录每个 build 的
  本地 pawn handle / entity system 两个全局、11 个字段偏移，以及「已知不可信字段」位掩码。
  换 pawn 时用 RTTI 类名自证（必须是 `C_CSPlayerPawn`），武器服务对象用
  `CCSPlayer_WeaponServices` 类名定位并缓存；类名不符连续 3 次即停用本地状态，不读脏数据。
- **schema 降级为交叉检查**：实测运行期 schema 会把 `m_pWeaponServices` 解析到 0x120，
  而真机布局是 0x12F0；同名不同类无法按名字区分，所以已验证 build 一律以表为准。
- **不可信字段不再拖垮整帧**：当前 build 的 lifeState / flags / inReload 找不到可靠偏移，
  改用 `|vz|` 判落地、弹匣下降判开火，而不是每帧 `return false`。
- **删掉被真机证伪的方案**：早期「从机器码签名找两个全局」会命中另一个子系统的同类解析器
  （解出的 handle 全局在对局里恒为 `0xFFFFFFFF`），代码、测试、探针输出已全部移除。
- **离线回归**：`tests/run.ps1` 统一跑 schema 描述符、hook 原语（多槽 VMT 还原 / ABI stub /
  并发探针）、移动、动画、切枪、开火闸门、合成层、武器表等全部测试。
- **真机验证**：本机 `0x6B171503` 的 `-insecure` 离线对局里，日志 `itemDef=61 / clip=12`
  与实际武器 `C_WeaponHKP2000` 完全一致，无形状校验 / 读取失败。

**状态：可构建、可回归、已在真机验证本地状态链路的测试版。所有 hook 默认关闭；
关闭时 DLL 一行内存都不写。不是“全部 CS:GO 手感已复刻”，也没有完成端到端 1 显示帧延迟验收。**

## 2.5 重构（手感链路）

- 服务端从单文件拆成 partial 模块：`FeelModel.cs`（玩家配置/预设）、`FeelWeapon.cs`（只读武器分类与冷却）、`FeelCommand.cs`（统一 `!feel` 入口）、`FeelTelemetry.cs`（v4 布局）、`BobFullCommands.cs`（cl_bob 全指令）。
- 删除已不再调用的 CS:GO deploy 时间改写代码（`ApplyDeployTiming` / `DeployByName` / 旧 schema 写入）。武器射速、切枪与换弹时间保持 CS2 原生。
- 出生当帧即下发 cvar，150ms 后再补一次，取代原来的 0.8s 延迟；消除出生后第一段移动仍用 CS2 原生晃动的空窗。
- 遥测扩到 160 字节 v4，新增武器分类 / 全自动 / 空仓 / 冷却 / 最近开火 tick。
- 兜底上扬改为「本地 `mouse1` 按下沿先起播，服务端 `fireSeq` 做确认 / 补发 / 150ms 超时撤销」，与切枪动画同一套本地优先策略；真实 punch 路径不变，避免双份后坐。

## 2.6 客户端合成层重写

- 手感动画拆成纯逻辑模块：`weapon_catalog`（逐武器 profile）、`compositor`（x/z 叠加与夹紧）；
  切枪/开火的本地优先规则现在在 `bob_apply` 工作线程里实现。`switch_state` / `fire_gate`
  保留为纯逻辑参考模块（测试覆盖），当前产品路径未调用。
- 服务端改为读 CS2 的 tick 字段：`NextPrimaryAttackTick` / `NextPrimaryAttackTickRatio` / `InReload` / `Clip1` / `VData.CycleTime` / `AnimClass`；不再查 CS:GO 的 `m_flNextPrimaryAttack`。
- 遥测扩到 192 字节 v5：新增 `deployRemaining` / `cycleTime` / `animHash` / `switchFlags`；客户端按 `192 → 160 → 144 → 128` 逐级回退。
- 切枪时长优先用服务端真实 deploy 剩余时间重定时；拿不到才回退到 `csgo_feel.ini` 的 `qieqiang_time` / `switch_duration_*`。
- 逐武器 profile 填入了本地 CS:GO legacy 的实测基准：直接解析 `pak01_dir.vpk` 里各武器 `v_*.mdl` 的 `ACT_VM_DRAW` 序列，`duration = (numframes - 1) / fps`；优先级为 `switch_*_<动画哈希>` → `switch_*_<类>` → ini 全局 → **逐武器 legacy 实测时长** → 内置逐类基准。
- 新增 `tools/legacy_anim/` 可复现抽取管线：`extract.py` 只读打开本地 legacy VPK，把 122 个 `models/weapons/v_*.mdl` 复制到 `tools/legacy_anim/mdl/`（2.7MB），解析出 77 个带 `ACT_VM_DRAW` 的序列，按 `m_iItemDefinitionIndex` 映射后生成 `client/src/legacy_anim_data.h`（41 把武器）。这条表补上了逐类中位数抹平掉的真实差异：CZ75-Auto 1.833s、AWP 1.250s（24fps）、MP9 1.200s、AK-47 1.000s。
- 新增 `!feel test` 测量模式：服务端记录引擎 deploy 剩余 / 射速 / 动画类名，客户端经共享内存回传「本地按下 → 服务端确认」延迟、实际曲线时长与幅度、实时 offset 与 bob 分量；结束时直接给出可粘贴回 ini 的 `switch_duration_*` 建议值。
- 新增渲染帧钩子：接管 `IDXGISwapChain::Present`，工作线程只算值，offset 在渲染线程写入；钩子不可用（Vulkan / D3D12 / 创建失败）或 3 秒内从未被调用时自动退回 2ms 工作线程直写。
- 新增 `tests/switch_state_test.cpp`、`tests/compositor_test.cpp`、`tests/weapon_catalog_test.cpp`；离线可验证本地起播、服务端确认/拾取/撤销、deploy 重定时、坐标夹紧与逐武器取值优先级。

## 已修正

- 以用户本地 `csgo legacy/csgo/cfg/default.cfg` 为证据：lat `0.33`、vert `0.14`、lower `21`、shift left/right `1.5/0.75`。cycle `0.98` 等未出现在该文件中的值仍是旧项目假设，不冒充本地实测默认。
- 客户端删除 WASD 猜速度、Space 固定 0.55 秒猜落地。
- **切枪动画的触发链**：本地 `GameStateRead` 看到的 active weapon handle 变化是主触发
  （和客户端预测的起枪同一帧）；服务端 `switchSeq` 只做**回执**（测本地→服务端延迟）
  与**拾取/自动切补播**。旧的窗口消息子类化（滚轮 / 侧键 / 1~5 / Q）已移除，
  `input_trigger` 键不再生效；本地误触由 300ms 无回执自动撤销。
  曲线首尾都严格回到原位，时长优先用逐武器 legacy ACT_VM_DRAW 实测值。
- **枪口上扬跟随引擎真实后坐角**：`CCSPlayerPawn` 自己没有 `AimPunchAngle` 属性，但后坐角挂在组件上——
  `pawn.AimPunchServices.PredictableBaseAngle`（`QAngle`）。服务端每 tick 读一次，随遥测下发，
  客户端按 `recoil_punch_gain × viewmodel_recoil_scale` 直接跟随，衰减仍由引擎的 `view_punch_decay` 负责。
  遥测不可用时自动退回「本地弹匣下降 + 服务端 `fireSeq` 兜底的固定 kick」路径。
  `aimpunch=1` 的客户端直读是另一条需要确认偏移的实验路径，默认关闭。
- **服务端参数重新生效**：遥测里的 `enabled / bob / animFlags / qieqiangAmount/Time / cl_bob*`
  现在直接被客户端消费，所以 `!csgo 0|1`、`!bob lower 20`、`csgo_qieqiang amt/time`
  会真正改变 DLL 的行为；服务端不在线时全部回退 ini 默认值。
- 服务端每 tick 发布真实速度、朝向、着地、武器、后坐角和 `cl_bob*` 参数；客户端用**本地直读**
  的速度/朝向做低延迟驱动，用遥测参数覆盖幅度。缺失、过期、死亡或 NaN 数据停用并恢复枪模基准。
- 本地状态读取按 build 标定（`game_state.cpp` 的 `kProfiles`）：两个全局 RVA + 字段偏移 +
  「已知不可信字段」位掩码。运行期用 RTTI 类名自证（pawn 必须是 `C_CSPlayerPawn`、
  武器服务必须是 `CCSPlayer_WeaponServices`），不符就停用（fail-closed）。
  schema 只作交叉检查：实测它会把 `m_pWeaponServices` 解析到 0x120，而真机是 0x12F0。
- 枪模的纵向效果改写 `viewmodel_offset_z`，不再把前后轴 `y` 当上下轴。
- 停止按未经核实的 deploy 表改写武器攻击时间；切枪、换弹、射击、弹道和命中保留 CS2 原生。
- 显式配置本机玩家 SteamID，不再用最后连接的人作为共享内存拥有者。
- 客户端内部也要求 `-insecure`（精确参数匹配，不再用子串）。不会绕过反作弊或完整性保护。

## 手感矩阵（客户端实际合成什么）

客户端只会写 `viewmodel_offset_x / z` 两个浮点（`y` 是前后轴，保持不动）。所有效果最后叠加成：

```
x = base_x + (bobLat + bobShift) * xscale
z = base_z + (bobVert - bobLower) * yscale + deploy(切枪) + recoil(上扬)
```

| 手感项 | 触发源 | 是否有实测依据 |
|---|---|---|
| 左右晃动 `bobLat` | 本地直读速度 + 朝向；幅度由遥测 `lat` 覆盖 | 幅度默认 `cl_bobamt_lat 0.33`（legacy `default.cfg`） |
| 上下晃动 `bobVert` | 同上，双频 | 默认 `0.14` 同上 |
| 跑动下沉 `bobLower` | 同上，速度平方 | 默认 `cl_bob_lower_amt 21` 同上 |
| 横移滞后 `bobShift` | 速度在视线法线上的分量 | 默认 `1.5 / 0.75` 同上 |
| 切枪下沉回弹 | 本地 active weapon handle（主）+ 服务端 `switchSeq`（回执 / 拾取补播） | 时长优先逐武器 legacy ACT_VM_DRAW 实测；幅度/时长可被服务端覆盖 |
| 枪口上扬 | 引擎真实后坐角 `AimPunchServices.PredictableBaseAngle`（遥测） | 真数据：跟随引擎给的角度，衰减是引擎自己的 `view_punch_decay` |
| （兜底）上扬近似 | 本地弹匣下降（主）+ 服务端 `fireSeq`（补发） | 只在读不到后坐角时启用；`recoil_kick` 是观感参数 |

可调项在客户端 `csgo_feel.ini`（`qieqiang` / `recoil` / `recoil_punch_gain` / `recoil_kick` /
`render_hook` / `switch_amount_<class>` / `switch_duration_<class>` / `switch_*_default` /
`allow_unverified_build` / `hooks` / `anim_*`），服务端侧用 `!qieqiang`、`csgo_qieqiang amt 0.7`、
`csgo_qieqiang time 0.4`、`!shangyang`、`!bob ...` 实时调。

聊天指令（命中后不广播）：

| 指令 | 作用 |
| --- | --- |
| `!csgo` | 看配置，只回 4 行：启用状态 + 晃动 / 切枪 / 上扬 |
| `!csgo 0\|1\|toggle` | 开关总手感（F8 绑的是 `!csgo toggle`） |
| `!feel` / `css_feel` | 统一入口：`!feel preset video` / `!feel diag` / `!feel test` / `!feel bob list` / `!feel qieqiang` / `!feel shangyang` / `!feel recoil` / `!feel reset` |
| `!feel test` | 开始 / 结束 30 秒实测；每切一次枪回显引擎 deploy 剩余、本地→服务端延迟、实际曲线与幅度，结束时给出 ini 建议行 |
| `!feel test now` | 不结束测量，只看当前实时 offset / bob 分量 / 速度与服务端武器状态 |
| `!feel 0\|1\|toggle` | 跟 `!csgo` 一样是总开关（子命令识别不到时才走这里） |
| `!qieqiang [0\|1]` | 看 / 切切枪动画 |
| `!preset [csgo\|pro\|cs2\|video\|off]` | 套预设；`video` = 视频控制台里显示的 20 / .2 / .2 / .98 / .5 |
| `!shangyang 0\|1`、`!bob 0\|1` | 单项开关 |
| `!bob list`（或只发 `!bob`） | 按视频格式回显 7 条 `cl_bob*` 指令和数值（6 位小数） |
| `!bob lower 20`、`!bob lat 0.2`、`!bob vert 0.2`、`!bob cycle 0.98`、`!bob up 0.5`、`!bob params 1` | 逐项实时调参 |
| `css_bob_lower_amt` / `css_bobamt_lat` / `css_bobamt_vert` / `css_bobcycle` / `css_bobup` / `css_bob_params` / `css_viewmodel_shift_left_amt` / `css_viewmodel_shift_right_amt` | 与控制台同名的查询/设置入口（不带值=查询，带值=设置） |

`cl_bob 0` 让客户端停止写入自定义 bob，保留 CS2 原生晃动；`cl_bob 1` 才使用本插件的 CS:GO bob。
`cl_bobup` 控制垂直晃动的向上占比（0.5 对称），`cl_bob_params 0` 回退到 legacy `0.33 / 0.14 / 21 / 0.98` 参数。
参数建议范围来自视频：`lower 5~35`、`lat/vert 0.1~2`；插件本身保留完整可调范围。

需要排查时才用 `css_csgo diag` 或 `!feel diag`：在 4 行配置后面追加「后坐角是真实还是近似 / 客户端是否注入 / 武器与连发 / 冷却 / F8 绑定状态」。

## 遥测布局（192 字节，v5）

服务端 `FeelTelemetry.cs` 单线程写，`sequence` 奇数表示正在写；客户端校验序号、时效（250ms）、
有限值与存活后才消费。v3 追加 `cl_bobup` / `cl_bob_params` / `cl_usenewbob`；
v4 追加武器分类 / 标志 / 最近开火 tick / 主攻击冷却；
v5 追加 deploy 剩余 / 射速 / 动画类名哈希 / 切换状态位。
老服务端只映射 160 / 144 / 128 字节时，客户端逐级退回并补默认值：

| 偏移 | 字段 | 偏移 | 字段 |
|---|---|---|---|
| 0/4/8/12 | magic / version / sequence / pid | 16/24 | tick / steamId |
| 32..44 | vx / vy / vz / yaw | 48/52/56/60 | flags / alive / enabled / bob |
| 64..84 | lower / lat / vert / cycle / shiftLeft / shiftRight | 88/92/96 | qieqiangAmount / qieqiangTime / animFlags |
| 100/104 | fireSeq（真实开火数） | 108/112 | recoilScale / punchDecay |
| 116/120 | punchPitch / punchYaw（引擎真实后坐角） | 124 | punchFlags（bit0 = 本帧有真实后坐） |
| 128 | bobUp（`cl_bobup`） | 132 | bobFlags（bit0 = `cl_bob_params`，bit1 = `cl_usenewbob`） |
| 144 | weaponClass（步枪/冲锋枪/手枪/狙击/霰弹/机枪/刀/投掷物/C4） | 148 | weaponFlags（bit0 全自动、bit1 栓动、bit4 无后坐、bit7 有冷却、bit8 空仓） |
| 152 | fireTick（最近一次真实开火的服务端 tick） | 156 | nextAttackDt（距下次主攻击秒数，0 表示未知） |
| 160 | deployRemaining（deploy 锁剩余秒数，0=不在开火锁） | 164 | cycleTime（当前武器射速，秒/发） |
| 168 | animHash（动画类名 FNV-1a） | 172 | switchFlags（bit0 换弹、bit1 deploy、bit2 有 deploy 时间、bit3 有射速） |

`animFlags`：bit0 切枪动画、bit1 枪口上扬、bit2 枪模上扬。
`punchFlags` bit0 为 0 时客户端自动退回开火计数近似。
`bobFlags` bit0 为 0 时客户端使用 legacy 参数并忽略服务端下发的幅度。
老客户端只认 `version == 1` 时结构体里这些字段是 0，行为退回纯 bob。

## 骨骼探针 / 每帧写入点（实验）

`hooks=1` 只是总闸；骨骼模块由 `anim_hook=1` 打开。默认 `anim_write=0`：只发现对象、
探测槽、写日志，不改骨骼。

```
hooks=1
anim_hook=1
anim_slot=auto
anim_slot_frames=30
anim_write=0     # 先跑一次，看日志里的 slot=N
```

一次探测流程：

1. `probe::SearchSkeleton` 从本地 pawn 出发，找通过四元数/矩阵自证、且**带 vtable 的对象**；
2. `bone::ProbeSlots(object, 2, 40, N)` 用一张 `VmtTable` 同时改多个槽，按**真实渲染帧**
   （Present 计数；没有渲染钩子时按 60fps 估算）统计每个槽的调用次数；
3. 取调用次数落在 `0.8~1.2 × 帧数` 的槽，写入 `csgo_feel.slots.ini`；
4. 确认日志后把 `anim_write=1`：安装常驻跳板——**先原样调用原函数（动画求值），
   再回调写一次骨骼**，最后恢复返回值。写入是整段读、整段写，每帧一次，不在 2ms 线程里累加。

槽持久化的语义：

- `anim_slot=auto`：优先复用 `csgo_feel.slots.ini`；删掉文件才会重新探针。
- `anim_slot=<数字>`：跳过探针，但仍要发现骨架；适合已知槽号时手工指定。
- `anim_slot=-1`：显式「只算不写」，**不会**加载保存的槽。
- `anim_write=0` 时即使槽有效也不装写点。

写入点相关的 host 回归（`client/host/hook-test.cpp`，已并入 `tests/run.ps1`）：
多槽单表还原到**原始 vtable 地址**、`vtable[-1]` RTTI 保留、ABI stub 的栈参数/浮点返回值、
并发 `ProbeSlots` 按帧计数，共 229 条断言。

## 独立移动补丁

产物：`D://code//csgo-feel-releases//movement//CSGOFeel.Movement.dll`（需 `build.ps1 -WithMovement`），与视觉客户端、GUI、原服务端插件独立。

它是**可选的松键快速停步玩法补丁**，不是 CS:GO 原版惯性：当已启用玩家存活、着地、普通行走、没有方向键和跳跃输入时，在 OnTick 中把水平速度归零，保留垂直速度。跳跃、空中、梯子、noclip、超过 350 u/s 的冲量不处理。

- 两道闸门都开才会改速度：服务端进程必须带 `CSGO_FEEL_MOVEMENT_LAB=1`，且受影响的 SteamID 被显式启用。
- `CSGO_FEEL_LOCAL_STEAMID` 指定的本机玩家默认算已启用，本机实验不必额外敲控制台命令。
- 放到自建服务器 `game/csgo/addons/counterstrikesharp/plugins/CSGOFeel.Movement/`。
- **服务器控制台**：`css_feelmove` 看闸门状态与计数；`css_feelmove <玩家slot> 0|1` 手动增减。普通玩家不能自己开启。
- 当前输入判定使用服务端数字按钮，不声称完整支持模拟摇杆。
- 无 NextFrame、延迟定时器或速度上限提升；但 OnTick 的输入/模拟阶段、客户端预测修正和真实停步时间仍需要进游戏测量。

### “1 帧”边界

这里实现的是“下一次服务端 OnTick 观察到松键即处理”的逻辑，不等于按键到屏幕 1 显示帧。64 tick 间隔约 15.625ms，而 144Hz 一帧约 6.94ms。不能用 2ms 轮询冒充 1 帧。客户端视觉已是本地直读 + `Present` 帧同步，但仍没有做按键到屏幕的显示延迟测量，不作 1 帧保证。

如果“1 帧快速”指一帧满速、一帧反向或别的动作，而不是松键快速停步，需要按该定义更换独立策略；本预览版没有把这些概念混为一谈。

## 构建

依赖：Windows、.NET SDK 10（服务端 / 注入器）、MSVC v143 + Windows SDK（客户端 DLL，C++20、`/MT`）。

一条命令，把**双端插件统一编成 DLL**，产物固定落在 `D:\code\csgo-feel-releases`：

```powershell
powershell -ExecutionPolicy Bypass -File .\build.ps1            # 只编双端
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Test      # 编完顺带跑回归测试
powershell -ExecutionPolicy Bypass -File .\build.ps1 -OutDir "D:\somewhere\else"   # 换输出目录
```

产物（只有 DLL、配置、安装脚本和清单，**没有任何 exe**）：

```
D:\code\csgo-feel-releases\
├─ server\CSGOFeel.dll            服务端插件（CounterStrikeSharp）
├─ client\CSGOFeelClient.dll      客户端视觉模组（注入 cs2.exe）
├─ client\csgo_feel.ini           客户端配置
├─ install.ps1 / install.bat      一键安装（目标机不需要任何编译工具）
├─ INSTALL.txt                    给最终用户的说明
└─ BUILD.txt                      构建时间 / Git 提交 / SHA256 清单
```

可选产物都要显式加开关，默认不构建：

| 开关 | 产物 | 说明 |
| --- | --- | --- |
| `-WithMovement` | `movement\CSGOFeel.Movement.dll` | 独立移动补丁，默认关闭 |
| `-WithGui` | `gui\CSGORestore.exe` | 离线 2D 近似模拟器（32MB 单文件） |
| `-WithInjector` | `build\injector\csgo-feel-injector.exe`（framework-dependent，约 160 KB） | 本机调试用；发布包里放的是自包含单文件版 |

几个实现细节：

- 客户端 DLL 被正在运行的游戏加载时会锁文件，构建自动改用 `-Tag auto` 换名编译，`releases\client` 里仍按正式名同步；
- `build.ps1` 每次会清掉交付目录里的 `csgo-feel-injector.*` 与根目录遗留 exe；发布包里的注入器由打包脚本单独放入 `client\`；
- 服务端 DLL 覆盖后 CounterStrikeSharp 会**热重载**，客户端 DLL 必须重启游戏重新注入。

## 注入器（发布包内置）

从 0.2.1 起，发布包 `client\` 里直接带一个 **自包含单文件** 的 `csgo-feel-injector.exe`
（win-x64，裁剪 + 压缩后约 11 MB；目标机不需要 .NET 运行时，也不需要任何编译工具）。

- 源码仍在 `tools/injector/`（`Program.cs` + `injector.csproj`，.NET 10 控制台程序），
  编译脚本 `build-injector.ps1`；
- `build-injector.ps1 -SelfContained` 产出的就是包里这份
  （`PublishTrimmed` + `EnableCompressionInSingleFile`，37 MB -> 约 11 MB）；
- 不带 `-SelfContained` 的产物约 160 KB，但要求目标机装有 .NET 10 运行时，只适合本机调试。

> 提醒：注入器属于「远程线程 + LoadLibrary」类工具，个别杀软 / 下载扫描器可能误报。
> 本项目只用于 `-insecure` 离线自建环境，代码可读可审计，不含任何反作弊绕过。

### 自己编译（30 秒）

```powershell
# 只要 .NET SDK 10，不需要 MSVC
powershell -ExecutionPolicy Bypass -File .\build-injector.ps1

# 产物：build\injector\csgo-feel-injector.exe
# 目标机没装 .NET 10 运行时？打成单文件自包含：
powershell -ExecutionPolicy Bypass -File .\build-injector.ps1 -SelfContained
```

也可以手搓，一行就够：

```powershell
dotnet build .\tools\injector\injector.csproj -c Release
# 产物：tools\injector\bin\Release\net10.0-windows\csgo-feel-injector.exe
```

### 使用教程

1. Steam 里给 CS2 加启动项 `-insecure`（离线自建环境；在线模式是受保护进程，注入会失败，本项目不做任何绕过）。
2. 启动 CS2，进到主菜单或地图。
3. 发布包 `client\` 下已经把注入器和 DLL 放在一起，直接执行：

   ```powershell
   .\csgo-feel-injector.exe cs2 CSGOFeelClient.dll
   # 多开时指定 pid：.\csgo-feel-injector.exe cs2:12345 CSGOFeelClient.dll
   ```

4. 看到 `注入成功，LoadLibraryW 返回模块句柄 0x...` 即成功；客户端日志在
   `client\build\csgo_feel_client_<pid>.log`，里面应出现「已接管游戏窗口」「共享内存已挂载」。
5. 嫌麻烦可以直接用 `client\run.ps1`：它自己找注入器，找不到就调 `build-injector.ps1` 现编一个再注入。

> 注入器只做 `OpenProcess` + `VirtualAllocEx` + `WriteProcessMemory` + `CreateRemoteThread(LoadLibraryW)`，
> 不改磁盘上的游戏文件、不碰反作弊、不联网。代码就在 `tools/injector/Program.cs`，几屏能读完。

## 一键安装（目标机器不需要任何编译工具）

发行包解开就是交付目录本身 —— 两个 DLL、配置、说明和两个安装脚本，**没有源码**。
想自己构建的走上面的 `build.ps1`；只想装上用的直接双击 `install.bat`。

```
csgo-feel-0.2.1\
├─ server\CSGOFeel.dll
├─ client\CSGOFeelClient.dll
├─ client\csgo-feel-injector.exe
├─ client\csgo_feel.ini
├─ BUILD.txt
├─ INSTALL.txt
├─ install.ps1
└─ install.bat
```

`install.ps1` 只用 Windows 自带的 PowerShell 5.1（Win10/11 都有）：不编译、不联网、不装运行时，
所以目标机器上没有 Visual Studio / .NET SDK 也能跑。

- **找产物**：只看脚本所在目录（`server\CSGOFeel.dll`、`client\CSGOFeelClient.dll`），
  找不到才看上一级；不会扫全盘，也不会去别处抓一个来路不明的 DLL
- **找 CS2**：`-Cs2Path` → Steam 注册表 `SteamPath` / `InstallPath` → `libraryfolders.vdf` 里每个库，
  逐个校验 `game\bin\win64\cs2.exe` 是否存在
- **装什么**：服务端 → `game\csgo\addons\counterstrikesharp\plugins\CSGOFeel\`；
  客户端 → `csgo-feel\`；`players.json` 若已存在则把 `Lat/Vert/Qieqiang` 对齐到 0.33 / 0.14 / on
- **幂等**：内容相同直接跳过，不同才覆盖并留 `.bak_<时间戳>`，可以反复双击
- **SteamID**：读 Steam 的 `loginusers.vdf`（`MostRecent`，没有就退到 `AutoLogin`），
  写成用户级 `CSGO_FEEL_LOCAL_STEAMID`；读不到会提示用 `-LocalSteamId` 补，否则客户端没有遥测不会晃
- **降级**：机器上没有 CounterStrikeSharp 目录时只装客户端，不中断

```powershell
.\install.bat                                                   # 双击即可
.\install.ps1 -DryRun                                           # 只打印，不写盘
.\install.ps1 -Cs2Path "E:\SteamLibrary\steamapps\common\Counter-Strike Global Offensive"
.\install.ps1 -LocalSteamId 7656119xxxxxxxxxx
.\install.ps1 -SkipServer                                        # 只装客户端
```

## 部署到 CS2 根目录

`deploy-cs2.ps1` 把上面三部分装进 CS2，并把配置对齐到本机 legacy 的实测值。
幂等：重复执行只覆盖产物，每次覆盖前生成带时间戳的 `.bak_*` 备份。

```powershell
# 部署并对齐配置（不写环境变量）
powershell -ExecutionPolicy Bypass -File .\deploy-cs2.ps1 -LocalSteamId <你的SteamID64>

# 同时写入用户级环境变量：CSGO_FEEL_LOCAL_STEAMID / CSGO_FEEL_MOVEMENT_LAB=1
powershell -ExecutionPolicy Bypass -File .\deploy-cs2.ps1 -LocalSteamId <你的SteamID64> -SetEnvironment

# 只移除移动补丁（服务端插件与客户端文件保留）
powershell -ExecutionPolicy Bypass -File .\deploy-cs2.ps1 -Undeploy
```

部署会做这些事：

- `plugins\CSGOFeel\CSGOFeel.dll`、`plugins\CSGOFeel.Movement\CSGOFeel.Movement.dll`
- `csgo-feel\CSGOFeelClient.dll` + `csgo_feel.ini` + 注入器
- `players.json` 的 `Lat/Vert` 改成 `0.33 / 0.14`，`Qieqiang` 置 `true`（切枪动画重新接上）
- `cfg\autoexec.cfg` 里的 `cl_bobamt_lat / cl_bobamt_vert` 对齐（这些指令在 CS2 已失效，仅作记录）
- 覆盖后逐文件比对 SHA-256，并校验 `players.json` 仍是合法 JSON

环境变量是补丁的闸门：缺 `CSGO_FEEL_MOVEMENT_LAB=1` 时移动补丁完全不改速度；
缺 `CSGO_FEEL_LOCAL_STEAMID` 时服务端不发布本机遥测，客户端模组就不会晃动。
两处都是**用户级**变量，只对之后新启动的进程生效——先完全退出 CS2，再从 Steam 启动。

## 视觉模组使用（本机离线实验）

1. 自建 Windows CS2 服务器安装 Metamod 和 CounterStrikeSharp API 1.0.377 对应环境，将服务端 DLL 放在 `plugins/CSGOFeel/`。
2. **启动服务端前**在同一 PowerShell 设置 `$env:CSGO_FEEL_LOCAL_STEAMID='你的SteamID64'`，再从该进程启动服务器。若同时测试移动补丁，再设置 `$env:CSGO_FEEL_MOVEMENT_LAB='1'`；服务器设 `sv_lan 1`。
3. CS2 客户端以 `-insecure` 启动，仅连接本机离线实验服务器。不要用于公网对局。共享内存不支持另一台主机或 Linux 遥测。
4. 用自己编译的注入器加载 `CSGOFeelClient.dll`（见上一节）。客户端需要本机遥测才晃动，缺失时不会用键盘伪造。
5. F8 只切换本地视觉；服务端 `!preset csgo` 重置参数。旧 players.json 可能保留旧幅度，应显式重置。
6. 停用后恢复 x/y/z 基准；换 DLL 必须退出游戏。DLL 固定至进程退出，避免工作线程代码被 FreeLibrary 卸载。

## 验证与尚未完成

- 全部项目已构建，0 警告 0 错误；711 项移动策略断言通过。
- C++ 测试覆盖静止相位、移动、NaN dt、重置、`cl_bobup` 单向上偏、128/144 字节共享布局、v1/v3 完整快照、奇数序号、超时、NaN 参数、死亡状态。
- 新增 `tests/anim_test.cpp`：切枪曲线（t=0 不瞬移、1/4 时长处达最低点且深度等于 amount、回到原点、尾部无台阶；连按重触发位置连续且不超过配置深度；误触撤销平滑淡出）、上扬弹簧（冲量方向、收敛回零、NaN dt / NaN 状态自愈）、后坐角映射（符号、线性缩放、±1.5 夹取、脏数据丢弃）、触发仲裁（本地优先、服务端回执被吞、拾取补播、序号回退只对齐）。
- 新增 `tests/weapon_catalog_test.cpp`：内置逐类基准、ini 全局覆盖、逐类覆盖、动画哈希覆盖的优先级，以及覆盖表容量边界。
- **逐武器 legacy 时长已验证**：`tests/weapon_catalog_test.cpp` 第 10 组断言覆盖 10 把代表性武器的实测 `sec`（AK-47 1.000 / M4A4 1.133 / M4A1-S 1.133 / AWP 1.250 / MP9 1.200 / CZ75 1.833 / R8 1.167 / XM1014 1.000 / CT 刀 1.000 / HE 1.000），以及「ini 逐类 > 逐武器」「ini 全局 > 逐武器」「动画哈希 > 逐武器」「无数据的 C4 / USP-S 退回逐类基准」四条优先级边界。
- `tools/legacy_anim/extract.py` 可重复运行：`cd tools/legacy_anim && python extract.py`。它只读 VPK，校验每个条目的 CRC32，不写游戏目录、不执行游戏二进制。收录口径为 `models/weapons/v_*.mdl`，取序列里第一个 `ACT_VM_DRAW`（退到 `_EMPTY` / `_SILENCED` / `_DEPLOYED`）。
- 原服务端预设文本冒烟测试通过；共享内存布局核对新增 `!feel test` 回传块（80 字节 / 20 字段）。
- `evidence/legacy-reference.json` 记录本地版本、5 个 bob 配置和二进制 SHA-256；VPK 目录读取 133676 条。目录中没有独立 `scripts/weapon_*.txt`，逐武器基准取自 VPK 内 122 个第一人称模型的结构数据（77 个带 `ACT_VM_DRAW` 时序，41 把映射到 `m_iItemDefinitionIndex`），不是编造的数值。
- **两个公认缺口**：C4（`itemDefIndex` 49）与 USP-S（61）在本地 legacy VPK 的 `models/weapons/` 下没有独立 `v_*.mdl`（C4 没有第一人称模型，USP-S 与 P2000 共用 `v_pist_hkp2000`），所以这两把仍走逐类基准，不作伪精度。
- `amount`（下沉深度）仍然逐类，不用逐武器包围盒推导：序列包围盒受姿势影响极大（MP5-SD 77 vs MP9 21.7 单位），拿它当深度代理会引入姿势噪声。这个取舍写在 `weapon_catalog.h` 的注释里。
- `!feel test` 的链路（服务端记录、共享内存回传、聊天回显、ini 建议）已实现并通过离线布局校验，但**没有再启动 CS2 实机跑一次**；回显里的延迟/幅度需要用户进游戏采集。
- 渲染帧钩子只覆盖 D3D11 的 `IDXGISwapChain::Present` / `Present1`；Vulkan / D3D12 会自动退回 2ms 工作线程。钩子本身没有在真实 CS2 渲染循环里验证过。
- 没有启动 CS2/Legacy 进行对照实测；未验证运行时 ConVar 绑定、CSS 加载、预测一致性、模拟摇杆、窗口热键与聊天输入场景。
- 当前机器 REA 没有可用的 Ghidra/Hopper/IDA 原生分析引擎；未恢复本地 CS:GO 的完整 bob、移动、后坐、散布、动画序列等算法。
- GUI 和客户端仍是近似模型，且 GUI 有独立演示平滑，不作逐帧一致承诺。
- 武器、后坐、换弹、声音、相机弹簧、原版移动、碰撞/台阶/坡面行为等完整复刻仍未完成。
- 当前机器 REA 没有可用的 Ghidra/Hopper/IDA 原生分析引擎；未恢复本地 CS:GO 的完整 bob、移动、后坐、散布、动画序列等算法。
- GUI 和客户端仍是近似模型，且 GUI 有独立演示平滑，不作逐帧一致承诺。
- 武器、后坐、换弹、声音、相机弹簧、原版移动、碰撞/台阶/坡面行为等完整复刻仍未完成。

背景参考：[Valve Source SDK 2013](https://github.com/ValveSoftware/source-sdk-2013)。Source SDK 的公开算法不能直接视作本地 CS:GO 算法，本预览版没有这样宣称。

仅限离线/本机自建研究，不含反作弊绕过。原 MIT/LICENSE/NOTICE 保留。
