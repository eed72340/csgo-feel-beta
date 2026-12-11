# CS:GO 移动模型（可执行参考实现）

本目录新增 `CsgoMovement.cs`：一个与 Source 引擎 tick 顺序一致、常量取 CS:GO 出厂值的
纯数学模型。`tests/Program.cs` 里有 12 条数值断言，`tests` 项目直接编译它，所以
`dotnet run` 就是验收命令。

## 一、来源（不是凭印象写的）

公式与调用顺序来自公开的 Source SDK 2013：`src/game/shared/gamemovement.cpp`
（本机副本：`D:\code\_research\gamemovement.cpp`，139,215 字节，
来自 https://raw.githubusercontent.com/ValveSoftware/source-sdk-2013/master/src/game/shared/gamemovement.cpp ）。
CS:GO 是同一份代码的分支，差异只在 cvars 与跳跃冲量。

`CGameMovement::FullWalkMove` 每 tick 的顺序（行号为该文件内行号）：

1. `CheckWater()` 失败时 `StartGravity()`：`v.z -= gravity*dt*0.5`
2. `if (mv->m_nButtons & IN_JUMP) CheckJumpButton();`（2059/2084 行）
3. 仍在地面时 `v.z = 0; Friction();`
4. `CheckVelocity()`（限速 3500 u/s）
5. 地面 `WalkMove()` → `Accelerate()`；空中 `AirMove()` → `AirAccelerate()`
6. `CategorizePosition()`（引擎用 trace 决定是否落地）
7. `FinishGravity()`：`v.z -= gravity*dt*0.5`
8. 落地则 `v.z = 0`

## 二、四条核心公式（逐字对应）

```
Friction()                        // 1610 行，只有地面才调用
  speed = |v|;  if (speed < 0.1) return;
  control = (speed < sv_stopspeed) ? sv_stopspeed : speed;
  drop = control * sv_friction * surfaceFriction * dt;
  newspeed = max(speed - drop, 0);
  v *= newspeed / speed;          // 整矢量按比例缩放

Accelerate(wishdir, wishspeed)    // 1820 行
  currentspeed = dot(v, wishdir);
  addspeed = wishspeed - currentspeed;
  if (addspeed <= 0) return;
  accelspeed = min(sv_accelerate * dt * wishspeed * surfaceFriction, addspeed);
  v += wishdir * accelspeed;      // 只沿 wishdir 加，不改变本 tick 的其它分量

AirAccelerate(wishdir, wishspeed) // 1705 行
  wishspd = min(wishspeed, GetAirSpeedCap());   // 306 行: return 30.f
  addspeed = wishspd - dot(v, wishdir);
  if (addspeed <= 0) return;
  accelspeed = min(sv_airaccelerate * wishspeed * dt * surfaceFriction, addspeed);
  v += wishdir * accelspeed;      // 除法：wishspeed 用原始值，不截断

CheckJumpButton()                 // 2352 行
  if (!(IN_JUMP this tick) || (IN_JUMP last tick) || !onGround) return;
  onGround = false;
  v.z = sv_jump_impulse;          // CS:GO 用 301.993377（SDK 是 sqrt(2*g*45)=268.33）
  if (!sv_enablebunnyhopping) 把水平速度按 maxSpeed 等比裁剪到上限
```

## 三、常量（CS:GO 出厂值）

| cvar | 值 | 作用 |
|---|---|---|
| sv_gravity | 800 | 重力，向上冲量 301.993 → 跳高 57.0 u |
| sv_accelerate | 5.5 | 地面加速 |
| sv_friction | 5.2 | 地面摩擦 |
| sv_stopspeed | 80 | 低速时摩擦的下限速度（决定"急停" |
| sv_airaccelerate | 12 | 空中加速 |
| sv_air_max_wishspeed | 30 | 空中每次只能朝目标方向补 30 u/s 的投影 |
| sv_maxspeed | 320 | 总上限；实际跑速由武器 max player speed 决定（刀 250、AK/M4 215、AWP 200…） |
| sv_maxvelocity | 3500 | 速度硬上限 |
| sv_jump_impulse | 301.993377 | 跳跃初速 → 57 u 跳高 |
| sv_enablebunnyhopping | 0 | 关闭时连跳不能叠速 |

## 四、模型跑出来的数（`dotnet run` 实测，64 tick，dt=15.625 ms）

```
[movement] accel 0.55s | stop 0.41s / 37.1u | jump apex 57.0u air 0.750s | airstrafe +30.0u/s | bhop crop 400->250
PASS: 722 assertions. Engine latency NOT measured.
```

含义与手算一致：

- 0 → 250 u/s 约 0.55 s（前段 +15~21 u/s 每 tick，越过 228.5 后 friction 与 accelerate 相抵，直接钉到 250）。
- 250 u/s 松键急停：0.41 s、37.1 u（≈0.94 m，1 u = 1.905 cm）。手算 = (250-80)/5.2 + 80²/(2*80*5.2) ≈ 40 u。
- 跳跃 57.0 u 高、0.750 s 滞空，与 v²/2g = 301.993²/1600 = 57.0 吻合。
- 空中单 tick 只给 30 u/s（不是 46.9 u/s —— 46.9 是 airaccel 的上限，先被 addspeed 截断）。
  这正是"空中急转只加 30 u/s、靠转向把 30 不断叠到侧向"的机制来源。
- 连跳在 sv_enablebunnyhopping=0 时起跳瞬间把 400 u/s 裁到 250。

## 五、这套代码能做到什么、做不到什么

能做到：
- 离线复现 Source 移动的每一 tick，可作为服务端策略/客户端预测的参考实现。
- 用同一份代码算"CS:GO 应该是什么速度"，和服务器上的真实速度逐 tick 对比。

做不到（结构性限制，不是没调好）：
- 玩家位置由服务器权威决定。CounterStrikeSharp 插件只能在 OnTick 里改写速度，
  客户端预测仍按 CS2 自己那套跑，写进去的速度会和预测分歧 → 拉扯/回弹。
- 要让手感真的等于 CS:GO，必须客户端预测和服务端走同一份代码。CS2 的移动代码
  没有公开符号，需要在 client.dll 里定位 `ProcessMovement`/`PlayerMove` 并接管，
  同时对服务端做同样处理；这不是插件层能完成的事。
- CS2 本身已经是 Source 移动的直系后代（accelerate/friction/airaccel 公式相同），
  所以"移动手感差异"主要不在加速/摩擦常数，而在 sub-tick 输入、76 tick、
  视角/动画反馈与网络插值。改常数能改到的空间比想象的小。
