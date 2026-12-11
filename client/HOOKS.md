# HOOKS.md —— 引擎级 hook 的边界、用法与验收

> 这份文档对应 `client/src/` 里四个 hook 模块。它们的目标不是「再加一点平移」，
> 而是绕开 `viewmodel_offset_x/y/z` 的数学上限，直接动引擎内部。
>
> **代码里所有 hook 默认关闭**（`hooks=0`）。仓库分发的 `csgo_feel.ini` 只把
> `hooks=1 + anim_hook=1 + anim_slot=auto` 打开做骨骼**探针**，`anim_write=0` 不写骨骼；
> 关闭 `hooks` 时 DLL 一行内存都不写，行为与 v0.2.0 完全一致。

---

## 0. 一句话结论

| 目标 | 手段 | 现在的状态 | 上限在哪 |
|---|---|---|---|
| 骨骼动画（切枪旋转） | 直接改 viewmodel 骨矩阵 | 算法 + 布局识别 + 探针已就绪，**写时机未确认** | 需要确认「每帧一次」的 vtable 槽 |
| 相机弹簧 | 计算 view 附加量 + 写入路径 | 模型已验证收敛，**加法没有落点** | 要接 usercmd / eye-angle 写入点 |
| 后坐角应用 | punch 模型 + 补偿量 | 模型已验证，**补偿同样缺写入点** | 同上；视觉路线可直接走 view_offset |
| 玩家移动预测 | 复刻 Source 移动模型 | 模型与真机公式一致，**usercmd 偏移未确认** | 改不了 usercmd 就只能测量，不能改移动 |

诚实说法：**四个模块里，只有「模型正确性」被证明了；「接进引擎」这一步还差一个写入点。**
这不是猜测，是代码里显式 fail-closed 的结果（见 §4）。

---

## 1. 为什么不继续用 viewmodel_offset

`viewmodel_offset_x/y/z` 是一个**平移**向量，作用在 viewmodel 根节点上：

- CS:GO 刀 / 枪的 `ACT_VM_DRAW` 中，模型在 3 个轴上都可能**旋转**（录屏实测：刀尖从右下
  → 水平 → 竖直向上，途中转过 ≥90°）。
- 平移向量无法产生旋转；`viewmodel_fov` 只改投影矩阵，也不会让模型转起来。
- 唯一能做出旋转的地方是**骨架的骨矩阵**本身。

所以切枪要做到「像」，必须走骨骼；其余三项（相机弹簧 / 后坐角 / 移动）本质上都是
「往视角或 usercmd 里加一个量」，不需要改模型，只需要**一个可信的写入点**。

---

## 2. 四个模块

### 2.1 `anim_hook.*`（namespace `feel::bone`）—— 骨骼级切枪

- 曲线与 `anim.cpp` 同源：`shape(t) = -(exp(-2t)·sin(2πt)) / 0.6065307`，
  `t=0` 与 `t=1` 严格为 0，`t≈0.25` 取到 −1。时长来自 `weapon_catalog`
  （本地 CS:GO `v_*.mdl` 的 `ACT_VM_DRAW` 帧数/fps：步枪 1.13s，其余 1.03s）。
- 支持 3 种骨骼布局：`Transform32`（pos12+pad4+quat16）、`Transform28`、`Matrix3x4`（48 字节）。
- `Detect()` 会抽样 4 根骨做**结构校验**：四元数模长 ∈ [0.95,1.05] 或矩阵三行基向量长度
  ∈ [0.9,1.1]；不满足就返回空骨架，`Rotate()` 直接返回 0 —— 不认识就绝不写。
- `Rotate()` 对每根骨做「绕枢轴刚体旋转」：位置 `p' = R(p − pivot) + pivot`，
  朝向 `q' = Δq · q`（左乘），写完 `FlushInstructionCache`（数据缓存一致性由 `VirtualProtect` 保证）。
- 旋转量：`roll = amountDeg·w`，`pitch = 0.35·amountDeg·w`，`pivot.z -= dropUnits·w`。
  即「转 + 沉」同时发生，接近 CS:GO 的抬手动作。

**未解决**：写骨骼必须发生在「动画求值之后、渲染提交之前」。在 `Present` 里写无效
（那时 GPU 已拿到本帧骨骼）。`ProbeSlots()` 就是用来找那个「每帧被调用一次」的槽。

### 2.2 `camera_hook.*`（namespace `feel::cam`）—— 相机弹簧

- 临界阻尼弹簧：`a = −k·x − 2√k·ζ·v`，默认 `k=170`、`ζ=1`（`recovery` 可调）。
- 输入事件：落地（`grounded` 上升沿且 `−vz ≥ landThreshold(150)`）给向下冲量
  `landGain·(fallSpeed/100)`；起跳给出向上冲量 `−jumpKick`；横移 `strafe` 经 12/s 低通产生 roll。
- 输出夹在 `±maxDeg(9°)`，写进 `view::Slot::Camera`。
- 离线验证过的数值：落地 400u/s 时峰值约 0.03°，6 秒内回到 0（临界阻尼无过冲），
  roll 在 `strafe=1` 时稳定到 1.2°。

数量级说明：这些角度是「有余味但不晃」的量级（CS:GO 的镜头冲击本来就只有零点几度），
不要指望它像电影镜头。

### 2.3 `recoil_hook.*`（namespace `feel::recoil`）—— 后坐角应用

两条路，语义完全不同：

- **视觉**（`compensation=0`）：punch 累积 + 指数回升（`decay=9`），写 `view::Slot::Recoil`。
  弹匣下降触发的 `OnShot` 会给 `punch.pitch -= perShotPitch·scale`（负 = 视角上抬），
  发布时取反 → 枪模/视角往下压。
- **补偿**（`compensation=1.0`）：把 `−punch·compensation` 加进 **usercmd.viewangles**，
  服务器也认 —— 这就是所有 RCS 的原理。

逐类竖直比例：步枪 1.0 / SMG 0.72 / 手枪 0.62 / 狙击 1.40 / 霰弹 1.10 / 机枪 0.95。
水平方向逐发左右交替（真实弹道前 5 发的锯齿）。

### 2.4 `prediction_hook.*`（namespace `feel::pred`）—— 移动预测

- 复刻 `csgo_movement`（与 `movement/CsgoMovement.cs`、`gamemovement.cpp` 同源）：
  `StepTick` = StartGravity(半) → TryJump → 地面 friction → Walk/AirMove → 位置积分 → FinishGravity(半)。
- `Observe()` 每 tick 用真实 `vx/vy/grounded/yaw` 对齐一份并行模型，
  跑一步算速差，EMA(0.98/0.02) 累积，每 600 tick 打一行
  `[pred] 模型偏差 EMA=… model=… actual=… grounded=…`。
  **这就是「我们到底像不像 CS:GO」的线上度量**，比任何手感描述都硬。
- `Solve()` 生成辅助输入：空中 → `AirStrafeInput`（wishdir 垂直于速度，每 tick 拿满 30u/s）；
  地面 A+D → `CounterStrafeInput`（wishdir = −normalize(v)，满幅反向）。
- `ApplyViewAdditive()` 把 `view::Sum()` 加进 viewangles（pitch ±89、yaw 折回 ±180、roll ±50）。

**关键区别**：改**预测**不会改服务器上的移动（服务器用同样输入自己再算），
只有改 **usercmd** 才真的改位置。所以 `Solve()` 只产出数值，写不写由调用方决定。

---

## 3. 锚点是怎么找的（不用特征码）

39MB 的 `client.dll` 里，函数序言（`48 89 5C 24 08` 之类）重复到没有信息量，
写死的字节特征码一次更新就全线失效。这里改用**字段偏移交叉引用**：

1. 已知 pawn 字段偏移（`m_angEyeAngles`、`m_iClip1`、`m_bInReload`、`m_iItemDefinitionIndex` …，
   由 `kProfiles` 按 build 标定、经 `GameStateOffsets()` 暴露（schema 只作交叉检查）；
   下面的历史数值只作对照）。
2. 扫 `.text` 执行节内存，找编码为 `[reg+disp32]` 且 `disp32 == 该偏移` 的指令
   （校验 ModRM 的 mod 位 == 10，避免把立即数当偏移）。
3. 用「往前遇到 0xCC/0x90/连续 0x00 即函数头」把命中归组到函数起点。
4. 对每个候选函数，统计它**同时**触及多少个不同字段 → `distinct` 权重最高；
   打分 `score = hits·2 + distinct·3 + (size≥64 ? 2 : 0)`。
5. `PickAnchor()` 只在「唯一且分数够」时返回地址；同分 / 无候选 / 分数不足 → 返回空 + 打日志。

本机实测（CS2 build 2026-11-02，`TimeDateStamp=0x6AE91E98`；新 build `0x6B171503` 的
客户端 pawn 布局差异很大：eye angles 实际在 `0x13A8`、clip 在 `0x1928`、itemDef 在 `0x149A`，
见 `VERSION_UPDATE_REQUIRED.md` 的标定表）：

| 偏移 | 含义 | 命中 | 函数数 |
|---|---|---|---|
| 0x3588 | eye angles | 6 | 2（`0xc72490`×5、`0xc60b40`×1） |
| 0x1488 | item def index | 5 | 4 |
| 0x1924 | clip | 15 | 9 |
| 0x1A38 | in reload | 24 | 9 |
| 0x3EC | flags | 65 | 36 |
| 0x3F4 | velocity | 373 | 297 |

结论：eye angles 是**极好的锚点**（只有 2 个函数），velocity/flags 太散只能当辅助特征。

---

## 4. fail-closed 是什么意思（很重要）

所有 hook 在「不知道」时的行为是**什么都不做**，而不是猜：

- `hooks=0` → `EngineHooksStart()` 只打一行日志，四个模块都不 Start。
- `anim_slot=-1` → 不发现骨架、不装写点，`Rotate()` 一次都不调（日志注明未确认槽）。
- `Detect()` 校验不过 → 空骨架，`Rotate()` 返回 0。
- `PickAnchor()` 同分/分数不足 → 空地址，模块不启用。
- `cam/recoil/pred` 未 Start → `Tick` 直接 return，不发任何原子写。

这套行为的代价是「可能一直不生效」，收益是**不会把游戏写崩**。

---

## 5. 离线验证（已验证，可复现）

```powershell
cd D:\code\csgo-feel-beta-clean\client
powershell -ExecutionPolicy Bypass -File .\host\build-hook-test.ps1
.\build\hook-test.exe
```

预期最后一行：`PASS: 76 assertions, 0 failed`。

覆盖内容：

- `hook_engine`：特征码解析/扫描、VMT 槽替换与还原、call-site 重定向与还原。
- `csgo_movement`：0→250 加速 0.547s、急停 0.406s/37.10u、跳跃 apex 59.37u / 滞空 0.781s、
  空中每 tick 30u/s 矢量增量、bhop 裁速 400→250、counter-strafe 反向满幅、subtick 量化。
- `anim_hook`：`Detect` 接受合法 Transform32（4 根骨校验通过）、拒绝全 0 缓冲；
  `Rotate` 把 `(1,0,0)` 绕 Y 转 90° 得到 `(0,0,-1)`，四元数仍为单位长度，枢轴骨不动。
- `camera_hook`：起跳上抬、落地向下峰值、6 秒收敛回 0、roll 跟随 strafe、Stop 清槽。
- `recoil_hook`：步枪 −1.55° / 补偿 +1.55°、第一发右偏 0.32°、第二发回正、手枪 < 步枪、
  指数衰减、未知类别不产生 punch。
- `prediction_hook`：两槽相加 (pitch 14.5 / yaw 19.5 / roll 1.0)、空值不写、
  空中辅助 active、A+D 反向、tick 量化。

---

## 6. 游戏内验收步骤（真机，按顺序）

前提：`-insecure` 启动 CS2；DLL 已注入；日志路径见 `log.cpp`（模块目录下 `csgo_feel_client.log`）。

**Step 1：只开日志，确认锚点**
```ini
hooks=1
anim_hook=0
camera_hook=0
recoil_hook=0
prediction_hook=0
```
看日志里每行 `[hooks]   fn=0x... hits=.. distinct=.. score=..`。
- 期望：`m_angEyeAngles` 只有 1~2 个候选且 score 明显领先。
- 若出现两行同分 → `PickAnchor` 会拒绝，日志会写 `ambiguous`，此时不要继续。

**Step 2：开预测测量（唯一可以立刻量化的部分）**
```ini
prediction_hook=1
prediction_assist=0
prediction_counter=0
```
在空地图做三件事并对比日志的 EMA：
1. 直线走 3 秒（W）→ EMA 应 < 5 u/s。
2. 突然松手 → EMA 会短时冲高后回落。
3. 跳起来做空中转向 → EMA 若持续 > 30 u/s，说明 `airAccelerate` 或 tick 率假设不对。

这一步不需要任何写入点，**现在就能跑**。

**Step 3：相机弹簧（需要写入点）**
先只算不写：`camera_hook=1` 但保持 `prediction_hook=1`，观察 `view::Slot::Camera` 的值
（可在 `report` 日志里加一行打印）。数值对但画面不动 = 写入点未接上，符合预期。

**Step 4：骨骼槽探测（唯一需要你在游戏里操作的步骤）**
切枪瞬间用 `ProbeSlots()` 扫 viewmodel 实体的 vtable 槽（调用点在发现流程里，
需要先有实体指针）。判据：`calls ≈ frames`（每帧一次，允许 ±20%）。
把确认的槽号填进 `anim_slot`，然后 `anim_hook=1`。
- 生效：切枪时枪模真的转起来（刀最明显）。
- 不生效 / 花屏：立刻 `anim_hook=0`。**这就是为什么要先 ProbeSlots 再写**。

---

## 7. 回滚

| 层级 | 操作 | 影响 |
|---|---|---|
| 全部 hook | `hooks=0` | 不写任何内存，等价 v0.2.0 |
| 单个模块 | `anim_hook=0` 等 | 该模块 Tick 直接 return |
| 骨骼写入 | `anim_write=0` | 只探测/记日志，不装常驻写点 |
| 骨骼全部 | `anim_slot=-1` | 只算曲线，不发现骨架/不写内存 |
| 全部（DLL 级） | F8 或删 DLL 重进 | 无残留（hook 在 `BobApplyStop` 里全部 Restore） |

`VmtHook` 与 `CallHook` 的析构都会还原原始字节；`EngineHooksStop()` 还会 `view::Clear()`。
没有任何「写了就不管」的补丁。

---

## 8. ini 键全表（新增部分）

```ini
hooks=0                # 总开关；0 = 不碰任何内存（发布默认是 1，只开骨骼探针）
anim_hook=0            # 骨骼级切枪
anim_slot=-1           # auto / 数字 / -1；-1 = 只算不写且不加载保存槽
anim_write=0           # 0 = 只探测；确认 slot 后改 1 才装常驻写入点
anim_slot_frames=30    # 探针观察的真实渲染帧数
anim_debug=0           # 1 = 打印锚点候选等细节
anim_deg=38            # 切枪途中最大 roll（度）
anim_drop=9            # 下沉量（世界单位）
camera_hook=0
camera_stiffness=170   # 弹簧刚度
camera_land=0.55       # 落地冲击增益
camera_roll=1.2        # 横移满速 roll（度）
recoil_hook=0
recoil_compensation=1.0  # 0 = 只视觉；1.0 = 完整 RCS
recoil_decay=9         # 指数回升速度
recoil_pitch=1.55      # 单发竖直 punch（度）
prediction_hook=0
prediction_assist=0    # 空中拉速辅助（生成输入，不自己写）
prediction_counter=0   # A+D 急停辅助
```

---

## 9. 还没做的（如实列出）

1. **骨骼写入点**：常驻跳板已经实现并离线验证（ABI 栈参数/浮点返回/CFG/还原），
   但「探到的槽是不是动画求值之后」仍只能在真机确认；默认 `anim_write=0`。
2. **usercmd 写入点**：`CUserCmd` 布局未随客户端发布，`ApplyViewAdditive` / `Solve`
   目前没有真实调用者。要接就得先确认 `viewangles` 与 `forwardmove/sidemove` 的偏移。
3. **相机/后坐的视觉落点**：现在写进 `view::Sum()` 后没有消费者（除非接上 §2.4 的写入点）。
   最快的替代方案是把这两个量合进已有的 `viewmodel_offset` 写入路径（纯平移近似，观感打折）。
4. **没有真机验证**：以上全部是离线断言 + 静态分析结论，游戏内一次都没跑过。
5. **DXGI 槽 22**：已在 `frame_hook.cpp` 用 `QueryInterface(IDXGISwapChain1)` 确认后才碰；
   REVIEW-2026-11-04 的 C2 已关闭。
---

## 10. 增量（对应需求 1/2/3/4 与计划表）

### 10.1 数学层 `math3d.h`（header-only，namespace `feel::math`）

「平移做不出旋转」要补的不是一句「改骨骼」，而是**能算对的四元数层**。
这一层是照着开源 3D 引擎（glm / Bullet 的公开数学约定）一步步实现的，不依赖任何第三方：

- `Vec3`（`Dot / Cross / Length / Normalize / Lerp`）、`Quat`（`Normalized / FromAxisAngle / FromEuler / operator* / Rotate / Slerp`）；
- `Mat3 / Mat4`（行主序）、`FromTRS = T·R·S`、`InverseRigid`、`RotationAboutPivot(q, pivot) = P(pivot)·R·P(−pivot)`；
- 约定写死：**右手系、右手法则、Z 轴向上**。旋转用 `v + 2·cross(q.xyz, cross(q.xyz, v) + q.w·v)`，不自创近似。

离线断言覆盖：X×Y=Z、绕 Z 90° 把 X 变 Y、`FromEuler` 的 yaw 与绕 Z 一致、四元数单位化、
Slerp 两端精确、绕枢轴 180° 的解析解、TRS 的缩放-旋转-平移顺序、`InverseRigid` 往返。

### 10.2 骨骼姿势层 `bone_pose.*`（namespace `feel::bone`）

分清三件事：local（相对父骨）/ world（逐级相乘）/ delta（额外旋转）。
切枪要的是「世界空间绕枢轴旋转 + **逐骨权重**」：

- `Pose::ComputeWorld()` 逐级相乘，父骨序号必须在自身之前，否则按根处理（不猜）；
- `Falloff(i, n, bendStrength)`：0 = 整块刚性（像铁板），1 = 只转末端（像甩鞭子）；
- `DrawShape(t) = −e^{−2t}·sin(2πt) / 0.6065307`：t=0 与 t=1 严格 0，t≈0.25 取 −1。

`anim_hook.cpp` 现在对每根骨做 `Slerp(identity, fullDelta, Falloff(i))` 再写回，
所以录屏里那种「根端几乎不动、刀尖甩出去」的形状有了数学依据，而不是整把枪一起刚性自转。

### 10.3 相机 / 视模型 bob：`view_bob.*`（namespace `feel::vbob`）

不再用手调的 44/30/34/9 像素常数，而是直接吃引擎 cvar 的语义：

```
rate  = (speed / speedCap) / cl_bobcycle        // 满速每 cl_bobcycle 秒一个完整周期
phase += dt · rate
wave  = sin(2π·phase)，再用 cl_bobup 把正半周乘 0.5/u、负半周乘 0.5/(1−u)
camera.up    = cl_bob · speed · wave            // 严格线性于速度，静止为 0
camera.right = cl_bob · speed · 1.4 · wave · strafe
viewmodel.up    = cl_bobamt_vert · ratio · 30 · wave
viewmodel.right = cl_bobamt_lat  · ratio · 22 · wave · strafe
viewmodel.lower = cl_bob_lower_amt · (1 − ratio) / 45 · 34
```

`bob_viewmodel=1` 时它接管视模型晃动（走既有的 compositor → viewmodel_offset 通路），
`bob_viewmodel=0` 时退回原来的 `bob.cpp`。**诚实标注**：cvar 名与默认值来自游戏，
相位映射是从 cvar 语义重建的 —— 引擎的 `CalcViewBob` 在公开 SDK 与泄漏源码里都没有函数体。

### 10.4 aimpunch：`aimpunch.*`（namespace `feel::punch`）

依据是 CS:GO 泄漏源码里的应用方式（`game/client/c_baseplayer.cpp:2350-2354`）：

```cpp
VectorAdd( eyeAngles, GetViewPunchAngle(), eyeAngles );
VectorAdd( eyeAngles, GetAimPunchAngle() * view_recoil_tracking.GetFloat(), eyeAngles );
```

→ 后坐是「引擎算好的角度 × 跟踪系数」，不是「按射速自己编」。
所以取数按可靠性排序，三级 fail-closed：

| 优先级 | 来源 | 条件 | 说明 |
|---|---|---|---|
| A | 共享内存遥测 | `punchFlags & kPunchLive` 且数值有限 | 服务端读 `CCSPlayer_AimPunchServices::m_predictableBaseAngle`，含武器差异与衰减 |
| B | pawn 直读 | `aimpunch_offset != 0` 且两个 float 有限且 `|v| ≤ maxDeg` | 偏移未确认时**不读内存** |
| C | 本地模型 | A/B 都不可用 | 退回 `recoil_hook` 的每发累积 |

发布统一由 `recoil_hook` 做（`FeedEnginePunch / SetEngineTracking`），避免两个模块写同一个槽叠加两次。
追踪系数就是 `view_recoil_tracking`：1.0 = 完全补偿，0 = 只看不动。

### 10.5 cvar 运行时探针（需求 4 的取证手段）

`diagnostics=1` 时启动会打印：

```
[cvar] cl_bob = 0.002000
[cvar] sv_accelerate = 5.500000
...
[cvar] 15/15 个运行时值已确认
```

这是「CS:GO 与 CS2 交叉验证」唯一不靠猜的方式：cfg 文件里根本没有这些赋值（`game/csgo/cfg` 只 grep 到投票/说话之类），
默认值编译在 DLL 里。详见 `movement/CROSSCHECK.md`。

---

## 11. 计划表与当前状态

| # | 需求 | 交付物 | 状态 | 证据 |
|---|---|---|---|---|
| 1 | 跟随引擎 aimpunch | `aimpunch.h/.cpp`、`recoil_hook` 的 engine 通路 | 完成（A 路需真机开遥测；B 路需 `aimpunch_offset`） | 离线断言：来源优先级、取反、tracking 缩放、NaN 拒绝 |
| 2 | 用数学一步步实现旋转 | `math3d.h`、`bone_pose.h/.cpp`、`anim_hook` 逐骨权重 + 每帧写点 | 完成（数学/布局/写点离线验证；写点位置待真机） | 绕枢轴 180° 解析解、TRS 顺序、层级跟随、刚体保距、末端跟随多于根端 |
| 3 | 采用 cl_bobcycle 采样 | `view_bob.h/.cpp` + `bob_viewmodel` 开关 | 完成（相位/占空比/线性已断言；未上真机） | 一周期回到相位 0、半速半圈、幅度线性、静止为 0、cl_bobup 上偏 |
| 4 | 移动公式交叉验证与施加位置 | `movement/CROSSCHECK.md` + `[cvar]` 探针 | 文档完成；施加位置给出 usercmd 设计，**偏移未确认前不写** | SDK 行号 + 参数表 + 已确认「cfg 不含这些 cvar」 |
| 5 | 尽力最优 | 上面全部 | — | `hook-test` PASS: 229 assertions, 0 failed |

### 仍未解决（不掩饰）

1. **骨骼写点位置**：常驻跳板已实现（原函数求值后写一次），但探到的槽是否真的是
   动画求值点，只能在 `-insecure` 真机确认；默认 `anim_write=0`。
2. **usercmd 偏移**：`CUserCmd` 布局未公开，仓库没有写死任何偏移；`prediction_hook` 只提供纯函数与测量。
3. **相机 bob 的位置落点**：`eye_hook` 提供站/蹲差分标定后的 eye origin 写入，但默认关闭，
   仍需真机确认偏移没有误判。
4. **真机验证**：以上全部是离线断言，没有一次在 `-insecure` 的真实对局里跑过。
5. **DXGI vtable 槽 22**：已用 `QueryInterface(IDXGISwapChain1)` 确认后才碰，旧风险已修。


---

## 12. 本轮四点（m00763）落地与验收

### 12.0 状态表

| 项 | 代码 | 状态 | 离线证据 |
|---|---|---|---|
| 1 ProbeSlots 自动找槽 | `probe_scan.h/.cpp` + `anim_slot=auto` | 修复并补齐：单表多槽、按渲染帧计数、常驻写点 | `hook-test` 多槽还原 / 并发探针 |
| 2 eye origin 写入口（自编译外挂侧接口） | `eye_offset.h/.cpp` + `eye_hook` | 完成（站/蹲差分标定 + fail-closed 写） | `eye: 11 条全绿` |
| 3 旧风险修复 | `frame_hook.cpp` | 完成（槽 22 只在 QueryInterface 确认存在时才碰） | 编译通过 + 逻辑断言 |
| 4 usercmd 偏移确认 | `usercmd_probe.h/.cpp` | 完成「自证器」，坐标仍未在真机落到指针上 | `ucmd: 9 条逻辑断言` |

总证据：`client\host\build-hook-test.ps1` + `build\hook-test.exe` → **PASS: 229 assertions, 0 failed**
（已并入 `tests\run.ps1`）。

### 12.1 骨骼槽自动标定（替代「猜槽号」）

Present 里写骨骼无效，因为 Present 在动画求值之后——写进去的骨头会被下一帧的求值覆盖。
正确位置是「每帧求值一次」的槽。流程：

1. `probe::SearchSkeleton({GameStatePawn()}, client, hits)`
   —— 先对 pawn 本身 `bone::Detect`，再扫 pawn 前 0x600 的指针字段逐个 `Detect`。
   只取 `depth>=2`（有 owner 对象、owner 的 vtable 在 client.dll 内）的命中；
   `depth==1` 是骨骼数组本身，没有对象/vtable，不能装写点。
2. `bone::ProbeSlots(owner, 2, 40, frames, probes)`：**参数是对象地址，不是 vtable**。
   内部用一张 `hook::VmtTable` 一次复制 vtable、同时改 2..40 的槽，只换一次对象 vptr；
   每个槽的跳板是 `mov r11,counter` / `lock inc [r11]` / `mov r11,original` / `jmp r11`
   （不碰 rax/al 和参数寄存器）。观察 **真实渲染帧**：`frame_clock.h` 由 Present 钩子推进，
   计数不动时 500ms 后按 60fps 估算。
3. `probe::PickPerFrameSlot(probes, frames)` 只接受 calls 落在 `[0.8,1.2]×实测帧数` 的槽；
   没有再退回任意 `perFrame` 候选并打日志。
4. `probe::SaveSlot(dir, slot)` → `csgo_feel.slots.ini`。复用语义：
   - `anim_slot=auto`：优先加载保存值；删文件才重新探针；
   - `anim_slot=<数字>`：跳过探针，但仍要发现骨架；
   - `anim_slot=-1`：显式只算不写，**不加载**保存值。
5. `anim_write=1` 时 `bone::InstallWritePoint(owner, slot)` 安装常驻跳板：
   **先原样调用原函数（动画求值），再回调 `OnFrame` 写一次骨骼**，最后保存/恢复
   rax/rdx/xmm0/xmm1 返回值。跳板用 `r11` 转发，栈参数复制到新帧，CFG 页已登记。
   写入是整段读 + 整段写（`WriteData`，一次 VirtualProtect），只在渲染线程每帧一次，
   不在 2ms 工作线程里累加。

还原顺序：`VmtTable` 只换一次 vptr、写回**原始 vtable 地址**（不是副本），并在
`patchedVtable_[-1]` 保留原 RTTI 定位符；探针先还原再释放 stub。`VmtHook` 的单槽版本
也改为写回 `baseVtable_`，多 hook 时必须逆序还原（文档已注明）。

设计选择：**每 3 秒最多跑一次**，失败 3 次后停止；没有任何槽满足条件就返回 -1，宁可不写。

### 12.2 视线偏移（eye origin）——vbob 的相机分量终于有落点

`m_vecViewOffset` 是 pawn 上 (x,y,z) 三个 float，站立 z≈64、蹲下 z≈46（差 18）。
`eye::ScanTriples` 先按「|x|,|y|≤0.75 且 z∈[20,90]」把候选收窄到个位数，
再用**站/蹲差分**锁定唯一解：`DiffStandCrouch(stand, crouch, 6, 30, &drop)` 只有恰好一个候选
的 z 下降落在 [6,30] 时才返回它的偏移，否则返回 -1（歧义 = 不写）。

写入用「基线 + 增量」而不是「直接加」：
`base = readZ - lastApplied`，写 `base + clamp(delta*gain, ±maxDelta)`。
这样每帧重复写不会自激累积，`Stop()` 时把 base 写回即还原。
读不到（offset<0 或 pawn 无效）时**一个字节都不写**。

接线：`eye_hook=1` 且 `bob_camera=1` 时，worker 在 vbob 采样后调用
`eye::Tick(GameStatePawn(), bobSample.cameraUp)`（bob_apply.cpp:457）。

### 12.3 DXGI 槽 22 越界读（旧风险，已修）

旧代码无条件按 `kSlotsToProtect = 24` 读 vtable 槽 22。`IDXGISwapChain`（非 1）只有 9 个槽
（0..8），读槽 22 是越界。
现在：`FrameHookStart()` 先对 swap chain 做 `QueryInterface(__uuidof(IDXGISwapChain1))`，
成功才用 23 个槽并挂 `Present1`，失败只用 9 个槽；`g_slotsProtected` 记录实际长度，
`FrameHookStop()` 按它定 `VirtualProtect` 长度。日志明确写「经 QueryInterface 确认 / 不存在」。

### 12.4 CUserCmd 布局自证

不猜偏移。`ucmd::Detect(buffer, bytes, refPitch, refYaw, layout)`：
在缓冲里找唯一的 `(pitch≈refPitch, yaw≈refYaw, |roll|≤1)` 三元组（±2° 容差、±180 环绕），
其后的 3 个 float 若都落在 ±450.5 内（usercmd 的 m_flForwardMove/SideMove/UpMove 量程）
则 score+2。只有 viewAngles 唯一命中且没有第二个同分候选时才返回 true。

**诚实边界**：检测器本身可靠（离线 9 条断言），但「cmd 指针从哪来」仍未解决——
`CreateMove` 的签名在 39 MB 的 client.dll 里没有稳定特征，本轮没有伪造成功。
`prediction_hook::ApplyViewAdditive` 有实现、无真实调用点。

### 12.5 真机验收顺序（每步都能单独回滚）

1. `hooks=1`，其余全 0 → 只看日志的 `[hooks] 锚点` 与 `[cvar]` 行，确认没有 "拒绝启用"。
2. `anim_slot=auto` → 日志出现 `[probe] 骨骼槽=N`，同目录生成 `csgo_feel.slots.ini`；
   若长时间没有输出，说明 `SearchSkeleton` 没找到骨架（pawn 布局或骨骼布局不符），不要开 `anim_hook`。
3. `prediction_hook=1 prediction_assist=0` → 只看 `[pred] 模型偏差 EMA`，这是纯测量，零写入。
4. `eye_hook=1` 前先按 §12.2 标定 `viewoffset_offset`；没标定时 `eye::Tick` 不写，日志会说明。
5. 全部确认后再逐个打开写入项（`anim_hook` / `camera_hook` / `recoil_hook`）。

### 12.6 仍未解决（本轮新增的已知边界）

1. `CUserCmd*` 的获取路径（`CreateMove` 特征码缺失）→ usercmd 侧全部悬空。
2. `ProbeSlots` 的跳板只在 `-insecure` 下验证过逻辑，未在真实渲染线程观察过调用频率。
3. 骨骼布局只覆盖 Transform32/28 与 Matrix3x4 三种；若 CS2 换成别的压缩格式，`Detect` 会全部拒绝（这是设计）。
4. 相机 bob 的写入口依赖 `viewoffset_offset` 标定成功，蹲/站切换时若恰好跨 tick 采样会误判（差分需要静止状态）。


---

## 13. 交互式签名 + CreateMove hook + 视线偏移自动标定

### 13.1 为什么这件事必须离线做

CreateMove 在 39 MB 的 client.dll 里 **不是** 一个能用固定字节序列认出来的函数：

* 它被 MSVC 的 PGO 拆成热段/冷段，.pdata 里是两条记录（0xD04140–0xD0415E、0xD0415E–0xD042F6）；
* 它没有符号、没有被 E8 直接调用（实测直接调用点 **0 个**）——它是虚函数，只能从 vtable 走；
* 它内部引用的字符串（cl: CreateMove - ...）在 39 MB 里能用 RIP 相对寻址找到 5 条，但这些字符串 **没有 8 字节绝对指针引用**，所以不能靠 RTTI/schema 表反查。

所以流程反过来：**先用结构锚点定位函数，再让程序自己从函数体里「打野」出一个唯一签名，运行时只认这个签名。**

### 13.2 sig-lab 工作流

```powershell
cd D:\code\csgo-feel-beta-clean\client\host
.\build-sig-lab.ps1
# 交互模式（列出候选，人工敲序号确认）
.\..\build\sig-lab.exe --dll "E:\...\game\csgo\bin\win64\client.dll"
# 全自动 + 变异自检
.\..\build\sig-lab.exe --dll "E:\...\client.dll" --auto --verify "E:\...\client.dll" --out ..\build\csgo_feel.sig.ini
```

它做的事，按顺序：

1. **PE 解析**（自实现）：镜像基址读 optional+24（PE32+，8 字节低半；读 +28 会得到 0x1）、节表、.text/.rdata/.pdata。
2. **函数边界来自 .pdata**，不是 0xCC 填充。原始 128,380 条。
3. **链式合并**：range.begin == last.end 且上一条结束字节不是 C3/C2/CC/EB/E9 就合并热/冷段，72,175 条。**不合并会选中函数中段**（0xD0415E 这种假起点）。
4. **字符串锚点按内容找**：FindStringsContaining("CreateMove") 会找齐 5 条日志串（0x1CA6470 / 0x1CA6650 / 0x1CA66C0 / 0x1CA6720 等），只按固定前缀找会漏。
5. **RIP 相对引用扫描**：把 .text 每个位置当 disp32，target = va + (i+4) + disp，命中字符串起点即一条引用。
6. **打分**：anchors*5 + refs*3 + (size 在 0x100..0x4000 时 +4) + (size>=0x400 时 +8)。
7. **打野**：从函数起点 **顺序解码** 指令，只把 disp32 / imm32 / imm64 / rel8 / rel32 换成 ??，disp8 保留（结构体成员偏移，保留才能发现版本变更）。逐次加长直到唯一。

当前实测结果（本机 client.dll，TimeDateStamp=0x6AE91E98、SizeOfImage=0x29A2000）：

| 项 | 值 |
|---|---|
| CreateMove RVA | **0xD04140** |
| 函数长度 | 3320 字节（合并后） |
| 结构锚点命中 | 5 条日志串 |
| 签名 | 48 8B C4 4C 89 40 18 48 89 48 08 55 53 57 41 55 48 8D A8 ?? ?? ?? ?? 48 |
| 长度 / 通配 | 24 / 4 |
| .text 内命中数 | **1** |
| 变异自检 | 改通配字节仍命中；改固定字节不命中 OK |

产物 build\csgo_feel.sig.ini：

```ini
createmove_rva=0xD04140
createmove_sig=48 8B C4 4C 89 40 18 48 89 48 08 55 53 57 41 55 48 8D A8 ?? ?? ?? ?? 48
createmove_len=24
```

> 游戏更新后签名失效是 **预期行为**：重跑一次 sig-lab 即可，代码里没有写死任何 RVA。

### 13.3 运行时 hook 路径（createmove_hook.cpp）

```
读 csgo_feel.sig.ini
  -> Pattern::Parse
  -> GetModuleInfo("client.dll")          // 参数是 const char*，不是宽字符
  -> ScanAll(..., ".text") 必须恰好 1 处  // 多于 1 处 = 签名失效，直接放弃
  -> FindVTableSlotOf(fn, 128) 找到承载它的 vtable 槽
  -> WriteProtected 改写那一格
  -> NoteHookInstalled(true)
```

detour 的签名故意写成 __fastcall Detour(void* self, void* a1, void* a2, void* a3)：**不假设 CUserCmd 在第几个参数**，把 a1/a2/a3 逐个当候选缓冲区做数值自证（ucmd::Detect：m_vecViewAngles 必须有限、|pitch|<=89、|yaw|<=180，且后续三个 float 落在 ±450.5），自证通过才写。

施加顺序：

1. applyView -> ucmd::ApplyAngles：把 view::Sum()（相机弹簧 + 后坐补偿）加到 m_vecViewAngles。**这是 RCS 的正解** —— 服务器认 usercmd 的视角，不认 ConVar。
2. applyMove -> pred::Solve + ucmd::ApplyMove：用 Source 移动模型解出 forward/side 覆盖，实现急停助手与空中加速助手；幅度夹 ±450（usercmd 上限，不是 250）。

任一步失败 -> 不写、只打一行日志。Stop() 把原指针写回。

### 13.4 视线偏移自动标定（解决「跨 tick 采样误判」）

**病因**：蹲/站切换的那几帧，viewOffset.z 处在插值斜坡上；单帧做差会得到 3~40 之间任意值，于是「差值唯一」永远不成立，或者锁到错误的候选。

**药方**：eye::Calibrator 是一台平台状态机，只有 **连续 plateauTicks（默认 8）帧、且窗口内 max-min <= tolerance（默认 0.35）** 的候选才算「平台」。斜坡帧永远进不了窗口。

```
Idle -> WaitStand -> WaitCrouch -> Locked
         ^______ 超时/歧义 -> Restart（最多 maxAttempts=3）-> Failed
         ^______ Locked 后每 revalidateTicks 复核 base 漂移 > driftTolerance 就重标
```

* 空中（!grounded 或 |vz|>5）或没蹲下 -> 清空所有窗口，不判失败。
* 采样一律 base = z - lastApplied，不会把自己的 bob 当成「蹲下的位移」。
* 站平台必须至少有一个候选 z 落在 [40, 90]（真站高约 64，蹲下约 46），否则不进入蹲阶段。
* Locked 且 **唯一解** 才返回 offset；有多个候选同时匹配 -> 判歧义，重试。

接线在 bob_apply.cpp：eye_hook=1 且 viewoffset_offset<0 且 eye_autocal=1 时每 tick 喂一次，锁定后自动写回 rt.eyeSettings.offset 并启用写入。

### 13.5 验证（离线，可复现）

```powershell
cd D:\code\csgo-feel-beta-clean\client
powershell -ExecutionPolicy Bypass -File .\build.ps1                 # exit 0，DLL 361,984 B
powershell -ExecutionPolicy Bypass -File .\host\build-hook-test.ps1
.\build\hook-test.exe                                                # PASS: 185 assertions, 0 failed
```

覆盖本轮新增：TestSigBuild()（真实序言 -> 长度 24、第 19..22 字节被打野、第 23 字节固定、唯一命中、变异两项）、TestCalibrator()（站 8 帧 -> WaitCrouch、抖动帧永不 Locked、稳定蹲 12 帧 -> Locked 且 offset/drop 正确、空中清窗口）、TestApplyCommand()（pitch/yaw 环绕/roll 夹取、全 0 不写、forward/side 夹 ±450、非法布局拒绝）。

### 13.6 本轮仍未解决

| # | 项 | 状态 |
|---|---|---|
| 1 | **真机验证** | 未做。需要 -insecure 起 cs2，先 sig-lab --auto --verify 确认签名，再开 createmove_hook=1 看日志 [cm] |
| 2 | detour 的参数顺序 | 靠数值自证兜住，不是靠反汇编确认；若三个参数都不是 cmd 指针，会静默不施加 |
| 3 | 视线偏移候选范围 | ScanTriples(pawn, 0x2000) 只扫 pawn 前 8 KB；若 m_vecViewOffset 在更后面，候选为空（日志会写明） |
| 4 | 相机 bob 的相位 | 仍用自算相位（vbob），没有真正采样引擎 CalcViewBob 的输出 |
| 5 | usercmd 布局 | 每台机器运行时自证一次，不落盘；重启后重新自证（成本约 1 tick） |
## 14. 本轮两点改进（m01200）：引擎 bob 采样 + detour 不再静默失败

上一轮留下的两条，正好是本轮要动的两个「静默失败点」。两条都已实现并离线验证。

### 14.1 采样引擎 CalcViewBob 的输出（src/engine_bob.*，namespace feel::ebob）

**问题**：vbob 用自算相位仿 `cl_bob*` 公式。即便参数取值正确，相位也永远和引擎不同步——引擎按自己的
`m_flBobTime` 累积，还叠加 `m_flMaxSpeed`、蹲下、落地惩罚的影响；服务器改 ConVar 时我们算的更错。
而 `CalcViewBob` 在 CS:GO 泄漏源码里**只有声明没有定义**，找不到函数体，也就没有特征码可打。

**做法**：不找 `CalcViewBob`，采样它的输出。

1. 六个 ConVar（`cl_bob` / `cl_bobcycle` / `cl_bobup` / `cl_bobamt_lat` / `cl_bobamt_vert` /
   `cl_bob_lower_amt`）的 `ConVar*` 与 `ConVarRef*` 在运行时由 `BindFloatCvar` 给出；
2. `hook::FindRipRefsToAny` 在 .text 里逐位置当 disp32 算 `at+4+disp`，找出**同时**引用这些锚点的函数
   （`mem.h` 的 `FindPointersTo` 只扫可写节的 8 字节绝对指针，扫不到 `[rip+disp32]`，所以单独实现）；
3. `hook::FindCallersOf` 拿 E8 调用点，`CallHook` 挂 detour；
4. detour 里按 (a2, a3, a4, a1) 顺序试「指向 3 个 float 的参数」，第一个通过 `PlausibleVector`
   （有限、|v|<1e4、不同时为 0）的就是引擎每帧写出的 eyeOrigin 增量，记录 `captureArg`；
5. 去掉直流：EMA(alpha=0.01) 就是静止眼位（z≈64），减去它得到纯抖动；采样进 256 格环；
6. `Poll(yaw, speed)` 按速度分静止/移动两组算峰峰值 → 状态机
   `probing → measuring → accepted/rejected`：移动组峰峰 ≥ `bob_engine_move_amp` 且
   静止组 ≤ `bob_engine_still_amp` 才 accepted；累计调用超过 `minSamples*24` 仍分不开就换下一个候选
   （最多 `maxCandidates=3` 个）。

**接线**：`bob_engine=1` 时 `bob_apply.cpp` 每 tick `Poll(game.yaw, grounded?speed:0)`；
相机上下起伏优先用 `sample.up`，采样无效时退回 vbob 自算相位，**两者不叠加**。

**为什么这样就够**：我们不需要知道 bob 公式，只需要那三个 float 的垂直分量。它与
`m_vecViewOffset` 同为世界单位，可直接喂 `eye::Tick`。校验不过就一个字节都不写（fail-closed）。

### 14.2 detour 不再「静默不施加」（src/cmd_source.* + createmove_hook 重写）

**问题**：旧 detour 只拿 a1/a2/a3 做数值自证，三个都不是 `CUserCmd*` 时当帧放行，
`detections` 永远停在 0，日志里看不出任何原因。

**做法**（四层，逐层加宽，命中即缓存）：

| 层 | 来源 | 说明 |
|---|---|---|
| 0 | 快路径 | 上一帧命中的指针，`DetectFromPointer` 容差 3°，绝大多数帧在这里结束 |
| 1 | 4 个寄存器参数 | rcx / rdx / r8 / r9（`CollectSources`，自动去 0/自身模块/代码段/重复） |
| 2 | 2 个栈参数 | `_AddressOfReturnAddress()` 的 frame[5]/frame[6] = arg5/arg6 |
| 3 | 栈帧拾荒 | 把 CreateMove 的栈帧当数据扫 0x1000 字节（8 对齐、非代码、非自身模块、非栈内），因为 `CUserCmd*` 常常只是它自己的局部变量 |

两轮容差（1.0° 再 3.0°）：`CreateMove` 可能早于 pawn 的 eyeAngles 回写，那一帧会略偏。
命中时打一行 `[cm] 命中来源=%s(%d) cmd=%p viewAngles=+0x%X … score=%d，共 %d 个候选`；
连续 240 帧零命中则 `WarnIfSilent` 打一次性告警，并在 `Status` 里置 `warned`，
提示先跑 `sig-lab --verify` 确认签名指向的确实是 CreateMove。

### 14.3 验证（离线，可复现）

```powershell
cd D:\code\csgo-feel-beta-clean\client
powershell -ExecutionPolicy Bypass -File .\build.ps1                 # exit 0，DLL 382,976 B
powershell -ExecutionPolicy Bypass -File .\host\build-hook-test.ps1
.\build\hook-test.exe                                                # PASS: 204 assertions, 0 failed
```

新增覆盖：`TestCmdSource()`（`CollectSources` 过滤/去重/保序/参数名 r9+arg6；
`ScavengeStack` 丢弃未对齐、代码段、自身模块、栈内地址，索引从 startIndex 递增，maxOut 截断）、
`TestEngineBob()`（`PlausibleVector` 拒全 0/NaN/超量级；`ProjectHorizontal` yaw=0/yaw=90 投影；
`SplitAmplitude` 静止组 0、移动组 1.0；未启动时 `Poll` 不可信、`Stop` 幂等）。

### 14.4 仍未解决

| # | 项 | 状态 |
|---|---|---|
| 1 | `bob_engine` 的锚点函数是否就是 CalcViewBob | 由行为校验兜住（振幅分不开就换候选）；日志 `[ebob] refs=… candidates=…` 会写明找到了几个 |
| 2 | detour 的 cmd 指针真伪 | 靠 viewAngles + ±450 数值自证，不是反汇编确认；真机上先看 `命中来源=` 日志确认稳定 |
| 3 | 相机 bob 的世界单位换算 | `sample.up` 直接当 `m_vecViewOffset.z` 增量用，未与引擎实际写入量做同帧对账 |
| 4 | 全链路真机 | 仍然零验证：需要在 `-insecure` 下开 `hooks=1 bob_engine=1 createmove_hook=1` 跑一局 |
