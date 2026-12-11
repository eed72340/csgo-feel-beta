# 移动手感交叉验证（CS:GO legacy ↔ CS2）

这份文档回答用户第 4 点：「公式正确但施加位置不对，这一块代码，互相对比 CS2 和 CS:GO 的根文件交叉验证修复」。

结论先说：**公式没错，插件的施加位置错了。** 插件能改的只有 `sv_maxspeed` / `sv_accelerate` 这类 ConVar，
而 CS:GO/CS2 的移动是「每 tick 用 usercmd 输入 → 引擎积分」，真正决定手感的是
`m_flForwardMove` / `m_flSideMove` / `m_vecViewAngles` 这三个字段，以及 tick 内的处理顺序。
改 ConVar 只能整体缩放，改不出急停、连跳裁速、空中加速这些形状。

---

## 1. 权威公式（Source SDK 2013，行号可复核）

本机副本：`D:\code\_research\gamemovement.cpp`（139,215 B）。

| 函数 | 行号 | 作用 |
|---|---|---|
| `ProcessMovement` | 1130 | 一次 tick 的入口 |
| `FullWalkMove` | 2023 | 地面/空中分支与调用顺序 |
| `CheckJumpButton` | 2352 | 起跳（调用点 2059 / 2084） |
| `Friction` | 1610 | 地面摩擦 |
| `Accelerate` | 1820 | 地面加速 |
| `AirAccelerate` | 1705 | 空中加速（含 30 u/s 的 air speed cap） |
| `WalkMove` | 1893 | 地面位移 |
| `AirMove` | 1751 | 空中位移 |
| `StartGravity` / `FinishGravity` | 1246 / 1682 | 重力前后各半 |

`gamemovement.h:104` 写死 `virtual float GetAirSpeedCap() { return 30.f; }`。

逐字公式：

```
Friction():
  speed = |v|;  if (speed < 0.1) return
  control = speed < sv_stopspeed ? sv_stopspeed : speed
  drop    = control * sv_friction * surfaceFriction * dt
  newspeed = max(speed - drop, 0);  v *= newspeed / speed

Accelerate(wishdir, wishspeed):
  currentspeed = dot(v, wishdir);  addspeed = wishspeed - currentspeed
  if (addspeed <= 0) return
  accelspeed = min(sv_accelerate * dt * wishspeed * surfaceFriction, addspeed)
  v += wishdir * accelspeed

AirAccelerate(wishdir, wishspeed):
  wishspd = min(wishspeed, GetAirSpeedCap() /* 30 */)
  addspeed = wishspd - dot(v, wishdir);  if (addspeed <= 0) return
  accelspeed = min(sv_airaccelerate * wishspeed * dt * surfaceFriction, addspeed)
  v += wishdir * accelspeed

CheckJumpButton():
  需要 IN_JUMP 边沿 && onGround;  SetGroundEntity(NULL)
  flMul = sqrt(2 * g * 45) = 268.33          // SDK 2013
  CS:GO 用 sv_jump_impulse = 301.993377      // 本仓库采用这个
```

tick 顺序（`FullWalkMove`）：StartGravity(−g·dt/2) → 若 IN_JUMP 则 CheckJumpButton →
若在地面：v.z=0 + Friction → CheckVelocity(3500) → 地面走 WalkMove / 空中走 AirMove →
CategorizePosition → FinishGravity(−g·dt/2) → 若在地面 v.z=0。**空中没有 friction**，
这一条是连跳与空中转向手感差异的根源。

## 2. 参数表：哪些是本仓库已验证的，哪些还没有

| 参数 | 本仓库取值 | 来源与状态 |
|---|---|---|
| `sv_gravity` | 800 | SDK 默认值；CS:GO/CS2 一致（待运行时确认） |
| `sv_accelerate` | 5.5 | CS 分支默认值；SDK 2013 的 HL2 是 10 |
| `sv_airaccelerate` | 12 | CS 语义（SDK 的 AirAccelerate 用 sv_accelerate，CS 用 sv_airaccelerate —— 混用会让空中拉速量级全错） |
| `sv_air_max_wishspeed` | 30 | `gamemovement.h:104` 写死 |
| `sv_friction` | 5.2 | CS 分支默认值 |
| `sv_stopspeed` | 80 | CS 分支默认值 |
| `sv_maxspeed` | 250 | 步枪/手枪基准值；狙击/AWP 200、机枪更低 |
| `sv_jump_impulse` | 301.993377 | CS:GO；SDK 2013 是 268.33 |
| tick | 1/64 = 0.015625 s | CS:GO 64 tick；CS2 有 subtick，见 §4 |

**没有验证的部分必须说清楚**：这些数是「CS 分支的默认值」，不是我在这台机器上读出来的。
仓库里唯一的证物 `evidence/legacy-reference.json` 里 **不含** 任何 `sv_*` 移动 cvar（grep 0 命中），
CS2 安装目录 `game/csgo/cfg/*.cfg` 里也没有（只有投票/说话之类）。

所以本仓库加了一个运行时探针（`bob_apply.cpp` 的 `ReportCvars()`，`diagnostics=1` 时打印）：

```
[cvar] cl_bob = 0.002000
[cvar] sv_accelerate = 5.500000
...
[cvar] N/15 个运行时值已确认
```

真机跑一次，把日志里的值与上表对比：**不一致就以日志为准**，然后改 `movement/CsgoMovement.cs` 与
`client/src/csgo_movement.cpp` 里的 `Params`。这是唯一不靠猜的交叉验证方式。

## 3. 「施加位置」到底错在哪

原来插件层的做法是：`OnTick` 里松键时把 `AbsVelocity` 水平分量清零（见 `movement/` 的 MovementPolicy）。
两个问题：

1. **它是在引擎已经算完之后覆盖结果**，不是改输入。引擎下一 tick 会用自己的 friction 再算一遍，
   于是「急停距离」变成了「0」，而不是 CS:GO 的 37 u（手算 (250−80)/5.2 + 80²/(2·80·5.2) ≈ 40 u）。
   手感上表现为「粘地」，停下太干脆。
2. **它没法表达空中加速**。`AirAccelerate` 每 tick 最多补 30 u/s，这是「形状」，不是数值大小，
   在结果层没有任何等价操作可以伪造出来。

正确位置有两处，按可行性排序：

- **A. usercmd（客户端）**：改 `m_flForwardMove` / `m_flSideMove` / `m_vecViewAngles`。
  这是唯一能真正改变移动的地方（服务器按 usercmd 重算）。本仓库已备好纯函数：
  `move::WishInput` / `CounterStrafeInput` / `AirStrafeInput` / `BestAirStrafeSide`，
  `prediction_hook.cpp` 的 `Solve()` 负责把状态翻译成输入。
  **缺口**：`CUserCmd` 的字段偏移没有公开，仓库里没有写死；需要真机确认后由一个写入点调用
  `pred::ApplyViewAdditive(float* viewAngles)` 与输入写入函数。没有确认之前宁可不写（fail-closed）。
- **B. 引擎移动函数（内联 hook）**：hook `ProcessMovement` / `Accelerate`，用自己的积分替换。
  技术上可行，但需要反汇编器搬指令做 trampoline，而 `hook_engine` 目前只做 call-site 与 VMT 级别的 hook，
  所以这条路线只是设计上成立，代码里没有实现。

## 4. CS:GO 与 CS2 的差异（只写能确认的）

| 项 | CS:GO (legacy) | CS2 | 影响 |
|---|---|---|---|
| tick 模型 | 固定 64 tick，输入按 tick 采样 | 官方服务器 64 tick，但**输入带 subtick 时间戳** | CS2 的连跳/急停窗口更细，同一套常量在 CS2 里手感会更「跟手」 |
| 移动积分 | 每 tick 一次 | 每 tick 一次 + subtick 插值 | 本仓库 `SubTickPolicy` 已把时间量化到 tick（`QuantizeSubTickTime`），没有伪造 subtick |
| 空中加速上限 | 30 u/s/tick | 同上（沿用 Source 逻辑） | 参数可复用 |
| 武器减速 | `m_flMaxSpeed` 由武器决定 | 同 | 换枪瞬间的减速曲线一致 |

也就是说：**公式可以跨版本复用，手感差异主要来自采样粒度，不来自常量。**
把常量抄对、把施加点放到 usercmd，就已经到「能复刻」的上限；再做就只能改积分本身。

## 5. 现在能验证到哪一步

离线（不需要游戏）：

```
cd movement && dotnet build -c Release && dotnet exec ..\tests\bin\Release\net10.0\FeelTests.dll
[movement] accel 0.55s | stop 0.41s / 37.1u | jump apex 57.0u air 0.750s | airstrafe +30.0u/s | bhop crop 400->250
```

真机：

1. `diagnostics=1` 打开，看 `[cvar]` 段，把 15 个值抄下来对比 §2；
2. `prediction_hook=1`、`prediction_assist=0`，看 `[pred] 模型偏差 EMA`：
   在平地直线跑动时 EMA 应当 < 5 u/s；急停/连跳时会拉大 —— 拉大的地方就是模型与引擎不一致的地方；
3. 把 EMA 拉大的场景逐个对回 §1 的公式，先怀疑 `surfaceFriction`、`sv_stopspeed` 与
   武器 `maxspeed`，这三项错一个就会整段对不上。

## 6. 已知风险

- 插件层（server）的方案我保留在 `movement/` 里，但它只适合「实验室白名单」自测，**不建议再扩展**：
  它在结果层覆盖速度，与引擎 friction 打架，越调越怪。
- 任何写 usercmd 的实现都属于「改输入」，服务器会照单执行 —— 这也是它唯一真正有效的原因。
