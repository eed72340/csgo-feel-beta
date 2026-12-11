# 客户端插件 · CSGOFeelClient

MSVC（C++20，`/MT` 静态链接）编译的 x64 DLL，由一个**从源码自行编译**的注入器
（`build-injector.ps1` → `build\injector\csgo-feel-injector.exe`，仓库不分发该 exe）加载进 `cs2.exe`，
把 **CS:GO 的手臂/枪模晃动（cl_bob）** 在 CS2 里还原出来。

> ⚠️ **仅限 `-insecure` 自建服务器 / 离线环境**。在线模式下游戏进程受完整性保护，
> 加载会直接失败；这是预期行为，本项目不含、也不会尝试任何绕过保护或反作弊的代码。

## 实现方式：不挂钩子，直接驱动 `viewmodel_offset_*`

CS2 删掉了 `cl_bob*`、`viewmodel_recoil`、`cl_viewmodel_shift_*`，但**保留了 viewmodel 偏移三件套**，
而且每帧都会读它们并作用到枪模上。所以不需要给渲染管线打钩子：

```
client.dll!0x8CEB90  ==  GetViewmodelOffsets(pawn, float* offsetXYZ, float* fov)
    lea rcx, [rip+...]        ; ConVarRef viewmodel_offset_x
    call 0x160AF0             ; ConVarRef::GetFloat：rax=[rcx+8]（ConVar*），xmm0=[rax+0x58]
    ...
    再 clamp 到 [-2.0, 2.5] 后交给 viewmodel 变换
```

- `ConVarRef` 对象（`client.dll` 内固定地址）：`0x2536920` = x，`0x2536930` = y，`0x2536940` = z
- `ConVarRef + 0x08` → `ConVar*`，`ConVar + 0x58` → `float m_fValue`
- DLL 起一个工作线程，按 `bob.cpp` 的 CS:GO 公式算出 lat / vert / lower / shift，
  写进 `viewmodel_offset_x`（左右 + 横移）与 `viewmodel_offset_z`（上下 - 下沉）；
  `y` 是前后轴，**不动**（旧版把它当上下轴是错的）
- 同一线程再叠加两层动画：**切枪下沉回弹**（本地 active weapon handle 变化触发；
  服务端 `switchSeq` 只做回执 / 拾取补播）与**枪口上扬**（优先跟随服务端遥测的
  `AimPunchServices.PredictableBaseAngle`；读不到时退回弹匣下降 + `recoil_kick` 弹簧）
- 速度 / 朝向 / 着地从本地 pawn 直读（低延迟）；服务端遥测覆盖 bob 幅度、武器上下文、
  后坐角和 `cl_bob*` 参数。旧的窗口消息子类化触发已移除。
- 这三个 ConVar 地址写死会随 Steam 更新失效，`cvar.cpp` 会按注册函数的代码特征重新扫描（见下）；
  pawn/武器偏移与两个全局按 build 写进 `kProfiles`，运行期用 RTTI 类名自证
  （schema 只作交叉检查，见 [`../VERSION_UPDATE_REQUIRED.md`](../VERSION_UPDATE_REQUIRED.md)），
  自证失败时停用本地状态。

### 已确认的事实（2026-10-31，client.dll 39,224,472 字节）

| 项 | 结果 |
| --- | --- |
| `cl_bob` / `cl_bobamt_lat` / `cl_bobamt_vert` / `cl_bob_lower_amt` / `cl_bobcycle` | 字符串 MISS |
| `cl_usenewbob` / `viewmodel_recoil` / `cl_viewmodel_shift_*` | 字符串 MISS |
| `viewmodel_offset_x/y/z`、`view_punch_decay` | 存在 |
| `client.dll` SHA256 | `d618bbf8e6afb36baa09b3a282035996a88300458c55d2aa5cb81f0495c0ec54` |

> Steam 更新后 `client.dll` 变了，上面的 RVA 会失效——DLL 会自动按代码特征重新定位，
> 并在日志里打印实际使用的 rva（`viewmodel_offset_x ref=... rva=0x...`）。
> 想手工重算时用 `tools\an\*.py`，见文末。
> DLL 运行时会**校验 ConVar 名字**，对不上会拒绝写入并把候选对象 dump 到日志，不会写坏游戏。

## 用法

```powershell
# 1) 编译（-Tag 避免覆盖正在被游戏占用的 DLL）
powershell -ExecutionPolicy Bypass -File .\build.ps1 -Tag bob1

# 2) 完全退出 CS2（受保护进程无法 taskkill，只能在 Steam 里正常退出）

# 3) 先开监视器，再启动 CS2（启动项加 -insecure）
powershell -ExecutionPolicy Bypass -File .\watch.ps1 -Tag bob1

# 4) 主菜单被注入后，进图测试：
#    F8 = 关闭 / 恢复本地视觉（服务端 enabled=1 时才允许本地打开）
#    真实换枪（滚轮 / 数字键 / 拾取）= 枪模先下沉再回弹
#    开火 = 枪模上扬后回正（需要服务端插件在线才有真实后坐角）
```

日志：`build\csgo_feel_client_<pid>.log`（带 pid，避免多开时抢句柄；`_SH_DENYNO` 共享，注入中也能读）。

### 参数：`csgo_feel.ini`（与 DLL 同目录）

```ini
enabled=1        # 注入即生效
bob=1            # 手臂晃动（幅度由服务端 PlayerPrefs / !bob 覆盖）
xscale=0.020     # 设计像素 -> viewmodel_offset 的横向换算（不是 cl_bobamt_lat！）
yscale=0.020     # 同上，作用在 Z 轴
diagnostics=0    # 1 = 注入时跑内存诊断（排查 ConVar RVA 失效用）；平时关着

qieqiang=1       # 1 开启切枪动画；0 是本地否决
# 旧键 qieqiang_amount/time 仍兼容，但只作为 Unknown 类回退；
# 全局覆盖请用 switch_amount_default / switch_duration_default。

recoil=1             # 枪口上扬
recoil_punch_gain=0.35  # 真实后坐角换算增益；方向反了取反
recoil_kick=0.30     # 只在拿不到真实后坐角时使用的每发冲量

# 版本门禁：0 = 类名自证失败就停用本地状态；1 = 强行启用（会警告，不解决偏移错误）。
allow_unverified_build=0

# 骨骼实验：hooks 是总闸；anim_write=0 只探测，确认 slot 后改 1。
hooks=1
anim_hook=1
anim_slot=auto
anim_slot_frames=30
anim_write=0
```

### 切枪动画怎么触发（同步的关键）

触发顺序是**本地优先**，不是「两源去重」：

| 链路 | 位置 | 角色 |
| --- | --- | --- |
| active weapon handle 变化 | `game_state.cpp` 本地直读 | **主触发**：和客户端预测的起枪同一帧 |
| 服务端 `switchSeq` | 遥测（服务端 `EventItemEquip` 计数） | **回执 + 兜底**：测「本地→服务端」延迟；拾取 / 空枪自动切时补播 |

旧的窗口消息子类化（`input_hook.cpp`）和 `input_trigger` 键已移除：滚轮/侧键不再需要
单独拦截，真实换枪后 active weapon handle 会变化，本地直读即可触发。

配套的时序约束：

- **回执被吞**：本地切换后 300ms 内到达的服务端 `switchSeq` 只更新延迟，不再播第二次；
- **误触/丢事件撤销**：本地切换后 300ms 没等到回执，按「拾取/自动切」处理并结束本地动画；
- **序号回退只对齐**：插件热重载把 `switchSeq` 归零不会被当成一次换枪。

曲线首尾必须是 0：`t=0` 从原位起步，`t=duration` 精确回到 0。
连按切枪时残余值由 `baseline` 接管并按 `exp(-10t)` 淡出，位置连续且不会比配置的深度更深。

日志里能看到时序：`切枪动画 本地起播 ...`、`切枪动画 本地→服务端确认 63ms（seq=18）`、
`切枪动画 服务端触发（本地无输入 → 拾取/自动切）`。

### 与服务端插件的通道

两条共享内存，都是本机进程间，不依赖 ConVar 与 `ExecuteClientCommand`：

| 通道 | 大小 | 方向 | 用途 |
| --- | --- | --- | --- |
| `Local\csgo_feel_telemetry_v1` | 192 B (v5) | 服务端 → 客户端 | 每 tick 快照：速度、着地、朝向、武器、真实后坐角、`cl_bob*` 参数、切枪/开火序号 |
| `Local\csgo_feel_v2` | 192 B | 双向 | 服务端偏好（enabled / qieqiang / amount / time）；客户端心跳 / 能力位；`!feel test` 测量回传（切枪延迟、实际曲线、实时 offset） |

客户端启动时 `StateOpen()` 映射 `csgo_feel_v2`，每秒心跳；服务端 `!csgo diag` 的
「客户端是否注入」和 `!feel test` 的客户端回传都走这条链路。旧服务端只有 80 字节时自动降级
（测量回传不可用，开关/心跳照旧）。

- 遥测用 `sequence` 奇偶 + 250ms 时效 + 有限值校验，任何一项不满足就**不写枪模**并恢复基准；
- 服务端换图 / 死亡 / 掉线时 `magic` 清零或快照失效，客户端会自动停手，不会冻在最后一帧；
- 老服务端（version 1）只给 bob，切枪动画那段字段为 0，客户端自动退回「只有 bob」。

排查用 `tools\state-probe.ps1`（加 `-Watch` 持续刷新），能直接看到两侧心跳和 `switchSeq` 变化。

### 关于进程保护

在线模式下 CS2 会把自身标记为受保护进程（PPL），此时远程加载会失败并返回系统错误
（`CreateRemoteThread` 87、`STATUS_PROCESS_IS_PROTECTED`）。

**这是预期行为，本项目不会尝试绕过。** 客户端模组只面向 `-insecure` 离线环境；
在该环境下进程不受保护，加载正常。失败时查看日志里的错误码即可。

## 已知局限

1. **默认只有平移**：`viewmodel_offset_*` 只能移动枪模位置。骨骼旋转是实验路径
   （`hooks=1` + `anim_write=1`，先用 `ProbeSlots` 确认槽），默认不装写点。
2. **速度/朝向来自本地直读**（`GameStateRead`，绑已验证 build）；服务端遥测只提供参数/后坐。
   版本不匹配时默认停用本地状态。
3. **相机 bob 是实验路径**：`eye_hook` / `vview_offset` 默认关闭；只开视模型 bob 时不影响世界镜头。
4. 玩家在游戏内改「视角模型偏移」设置会被下一帧覆盖，直到按 F8 关闭。
5. **共享内存只有一个槽位**：只服务 `CSGO_FEEL_LOCAL_STEAMID` 指定的本机玩家；同一台机器多开时只到其中一人。
6. 注入后换新版 DLL 仍需重启游戏（进程内已加载的模块不会被替换）。
7. 同一个 `cs2.exe` 只允许一份 DLL 生效（进程级命名互斥体）：重复注入时后进来的那份只加载、不接管，
   日志会写明。

## 源码结构

| 文件 | 职责 |
| --- | --- |
| `src/main.cpp` | DllMain（只建线程）+ 初始化线程（日志、bob、诊断） |
| `src/cvar.cpp/.h` | 定位 `viewmodel_offset_x/y/z` 并读写 `ConVar::m_fValue` |
| `src/game_state.cpp/.h` | 本地 pawn / 武器 / 速度直读（按 build 标定 + RTTI 自证 + 结构自检） |
| `src/schema_offsets.cpp/.h` | 从镜像 schema 描述符解析字段偏移（交叉检查 / 未知 build 初值；纯函数，可离线断言） |
| `src/bob_apply.cpp/.h` | 2ms 工作线程：本地状态 + 遥测参数 → bob / 切枪 / 后坐 → 写 ConVar；F8 急停、退出还原 |
| `src/anim_hook.cpp/.h` | 骨骼探针（`ProbeSlots`）与常驻每帧写入点（`InstallWritePoint`） |
| `src/hook_engine.cpp/.h` | VmtHook / VmtTable / CallHook / ABI stub / 受控读写 |
| `src/probe_scan.cpp/.h` | 从 pawn 出发发现带 vtable 的骨架 owner |
| `src/frame_hook.cpp/.h` | IDXGISwapChain::Present 帧同步 + `frame_clock` 帧计数 |
| `src/state.cpp/.h` | 与服务端插件共用的 192 字节控制/测量共享内存 |
| `src/telemetry.cpp/.h` | 服务端 192 字节 v5 遥测快照（seqlock + 缓存校验） |
| `src/input_hook.cpp/.h` | 旧窗口消息子类化，已不再调用（保留源码备查） |
| `src/bob.cpp/.h` | 晃动物理（与 GUI 的 `Sim.cs` 同源） |
| `src/log.cpp` | 线程安全 UTF-8 日志（每进程一个文件，`_SH_DENYNO`） |
| `src/mem.cpp` | 模块信息、`SafeRead`（VirtualQuery 校验）、特征码/指针扫描 |
| `src/sdk.cpp` | `CreateInterface` → `VEngineCvar007`、ICvar vtable dump（只读诊断） |
| `host\host.cpp` | 最小宿主，验证 DLL 在非游戏进程不崩 |

## 重新定位（Steam 更新后）

```powershell
cd tools\an

# 1) 找字符串 + 引用它的注册函数
python scan_xref.py "<...>\client.dll" viewmodel_offset_x viewmodel_offset_y viewmodel_offset_z

# 2) 按 .pdata 边界看注册函数，拿 ConVarRef 的 lea rcx,[rip+...] 目标
python func_at.py "<...>\client.dll" <注册函数 rva>

# 3) 检查 ConVarRef 被哪里使用（应能看到 GetViewmodelOffsets 与两个上层调用者）
python scan_obj.py "<...>\client.dll" <ConVarRef VA> 0x100
```
