# CSGO-Feel 骨骼突破 - 阶段 1：环境准备

**日期**：2026-11-28  
**目标**：建立骨骼写入点的可验证测试环境

---

## 检查清单

### 1. 配置文件状态

**当前 client/csgo_feel.ini**：
- ✅ `hooks=0`（默认关闭，安全）
- ✅ `anim_hook=0`（骨骼钩子关闭）
- ✅ `anim_slot=-1`（未确认槽位，只算不写）
- ✅ 已有自动标定机制：anim_slot=auto 时每 3 秒扫一次 vtable

### 2. 需要修改的配置（探测模式）

```ini
# client/csgo_feel.ini - 探测模式配置

# 总开关：启用引擎级钩子
hooks=1

# 骨骼钩子：启用自动探测
anim_hook=1
anim_slot=auto          # 自动探测 vtable 槽位
anim_deg=38             # 旋转幅度（度）
anim_drop=9             # 下沉深度
anim_bend=0.55          # 弯曲强度

# 诊断输出：启用详细日志
diagnostics=1

# 渲染帧钩子：启用（探针需要 Present 同步）
render_hook=1
```

### 3. 前置条件验证

#### CS2 版本检查
```powershell
# 检查 CS2 安装路径
$cs2Path = "E:\SteamLibrary\steamapps\common\Counter-Strike Global Offensive"
Test-Path $cs2Path

# 检查 client.dll 时间戳
$clientDll = Join-Path $cs2Path "game\bin\win64\client.dll"
(Get-Item $clientDll).LastWriteTime

# 读取版本信息
$versionInfo = [System.Diagnostics.FileVersionInfo]::GetVersionInfo($clientDll)
$versionInfo | Select-Object ProductVersion, FileVersion, FileName
```

**预期输出示例**：
```
True
2026-11-28 10:15:32

ProductVersion  : 1.0.0.0
FileVersion     : 1.0.0.0
FileName        : E:\SteamLibrary\...\client.dll
```

#### CS2 启动选项验证
```bash
# 必需启动选项
-insecure              # 允许客户端修改
-novid                 # 跳过开场视频（可选）
-console               # 启用控制台（必需）
+sv_lan 1              # 局域网模式
```

### 4. 构建验证

```bash
cd client
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1 -Test
```

**预期输出**：
```
[build] 配置：Release x64
[build] 编译 CSGOFeelClient.dll
[build] 运行测试套件
  ✓ anim_test.exe: 25 / 25 通过
  ✓ compositor_test.exe: 18 / 18 通过
  ✓ weapon_catalog_test.exe: 32 / 32 通过
[build] 完成：dist/CSGOFeelClient.dll (412 KB)
```

### 5. 注入器准备

**注入器位置**：
- `tools\injector\csgo-feel-injector.exe`

**验证注入器**：
```bash
# 测试注入器（CS2 未运行时）
tools\injector\csgo-feel-injector.exe --version
# 预期：显示版本信息，不报错
```

---

## 操作步骤（执行前确认）

### Step 1：备份现有配置
```bash
cp client/csgo_feel.ini client/csgo_feel.ini.backup-2026-11-28
```

### Step 2：应用探测配置
```bash
# 修改 client/csgo_feel.ini
# 将 hooks=0 改为 hooks=1
# 将 anim_hook=0 改为 anim_hook=1
# 将 anim_slot=-1 改为 anim_slot=auto
# 将 diagnostics=0 改为 diagnostics=1
# 将 render_hook=0 改为 render_hook=1
```

### Step 3：重新构建（带探测配置）
```bash
cd client
powershell -NoProfile -ExecutionPolicy Bypass -File .\build.ps1
```

### Step 4：准备离线对局环境

**CS2 控制台命令序列**（启动后执行）：
```
sv_cheats 1
sv_lan 1
mp_warmup_end
bot_kick
mp_autoteambalance 0
mp_limitteams 0
mp_roundtime 60
mp_freezetime 0
mp_respawn_on_death_ct 1
mp_respawn_on_death_t 1
map de_dust2
```

### Step 5：注入测试

**流程**：
1. 启动 CS2（带 -insecure -console）
2. 进入离线对局（执行上述控制台命令）
3. 注入 DLL：
   ```bash
   tools\injector\csgo-feel-injector.exe cs2 client\build\Release\CSGOFeelClient.dll
   ```
4. 观察控制台输出

**预期日志示例**：
```
[csgo-feel] v0.2.0 加载
[hooks] 总开关 hooks=1
[hooks] anim_slot=auto：等本地 pawn 就绪后自动找骨骼对象并标定 vtable 槽
[render] 渲染帧钩子：vtable=0x... slots=23 Present=0x... Present1=0x...
[render] 渲染帧钩子：Present 已在渲染线程上被调用
[bone] 自动标定：找到骨骼对象 0x...
[bone] ProbeSlots: 扫描 vtable [2, 40]，30 帧...
```

---

## 阶段 1 验收标准

- [ ] `csgo_feel.ini` 探测配置已应用
- [ ] 客户端 DLL 重新构建无错误
- [ ] CS2 离线对局环境可正常启动
- [ ] 注入器成功加载 DLL（无崩溃）
- [ ] 日志中出现 `[bone] 自动标定` 或 `[bone] ProbeSlots` 相关输出

---

## 风险与降级

**风险**：探针可能导致崩溃（写入不合法的 vtable 槽位）

**降级方案**：
1. 若 CS2 崩溃，恢复备份配置：
   ```bash
   cp client/csgo_feel.ini.backup-2026-11-28 client/csgo_feel.ini
   ```
2. 重新构建并注入（hooks=0 模式）
3. 记录崩溃时的日志输出（如有）

**安全机制**（已内置）：
- `anim_hook.cpp:251`：ProbeSlots 只在合法骨骼对象上执行
- `anim_hook.cpp:114`：ValidateTransform 校验四元数模长和位置有限性
- `bob_apply.cpp`：vtable 写入前 `VirtualProtect` 检查权限

---

## 下一步

**阶段 1 完成后**：进入阶段 2「现场探测」
- 执行 ProbeSlots，统计 vtable [2, 40] 的调用频率
- 识别「每帧恰好 1 次」的槽位
- 记录候选槽位到 `tools/bone_probe_results.json`

**预计完成时间**：阶段 1（1–2 天）→ 阶段 2（2–3 天）


---

## 阶段 1 执行记录

**日期**：2026-12-09（修订）  
**状态**：探针/写点代码修复完成，等待真机验证

### 完成项
- [x] `csgo_feel.ini` 探测配置：
  - `hooks=1`、`anim_hook=1`、`anim_slot=auto`、`anim_slot_frames=30`
  - `anim_write=0`（先只探测）、`render_hook=1`
  - `diagnostics=0`、`anim_debug=0`（启动扫描默认关）
- [x] 修复 ProbeSlots/VmtHook 的两个 P0：
  - 参数约定改为**对象地址**；probe 内部用一张 `VmtTable` 同时改所有槽；
  - 还原写回**原始 vtable 地址**，保留 `vtable[-1]` RTTI，先还原再释放 stub；
  - `VmtHook` 单槽也写回 `baseVtable_`，多 hook 逆序还原。
- [x] 探针按**真实渲染帧**计数（Present 计数器），不再假设 60fps。
- [x] 常驻写点：`anim_write=1` 时安装 ABI 安全跳板，先调原函数再写一次骨骼；
  整段读/整段写，不再在 2ms 线程累加。
- [x] 配置语义修正：`anim_slot=-1` 不再加载保存槽；`auto` 复用保存槽；
  `qieqiang_amount/time` 只作 Unknown 回退，不再抹掉逐武器实测时长。
- [x] 版本适配改为「按 build 标定 + 运行期 RTTI 自证」：两个全局/字段偏移写进 `kProfiles`，
  schema 只作交叉检查（实测会同名不同类解析错）；不可信字段用等价量替代。
- [x] 客户端 DLL 编译成功（约 390 KB），hook-test 229 断言全绿。

### 待执行项（真机）
- [ ] CS2 离线对局环境准备（`-insecure -console`）
- [ ] 注入 DLL，确认日志出现 `[hooks] 骨骼对象搜索`
- [ ] 确认 `[bone] 探针已装 N 个槽，观察 30 帧`
- [ ] 记录 `[bone] slot N calls=... perFrame=1`
- [ ] 确认 `[hooks] 槽标定结果 slot=N` 与 `csgo_feel.slots.ini`
- [ ] 人工确认该槽是动画求值之后，再把 `anim_write=1`

### 下一步操作

**方案 A：立即测试（需 CS2 运行）**
1. 启动 CS2（带 `-insecure -console`）
2. 进入离线对局
3. 注入 DLL：
   ```bash
   cd D:/code/csgo-feel-beta-clean
   tools/injector/bin/Release/net10.0-windows/win-x64/csgo-feel-injector.exe cs2.exe client/build/CSGOFeelClient.dll
   ```
4. 观察 `client/build/csgo_feel_client_<pid>.log`

**当前版本适配**：已验证 build 有 `0x6AE91E98 / 0x29A2000` 与 `0x6B171503 / 0x2996000`
两行；新 build 需要按 `VERSION_UPDATE_REQUIRED.md` 在离线对局里标定一次（约 10 分钟）后
写进 `kProfiles`。运行期会用 RTTI 类名自证，指错会立即停用而不是读脏数据。
`allow_unverified_build` 保持 0。
详见 [`VERSION_UPDATE_REQUIRED.md`](VERSION_UPDATE_REQUIRED.md)。

**预期日志关键字**：
- `[hooks] 骨骼对象搜索：N 个通过自证的候选`
- `[bone] 探针已装 N 个槽，观察 30 帧（按渲染帧计数）`
- `[bone] slot N calls=... perFrame=1`
- `[hooks] 槽标定结果 slot=N`
- `[hooks] 已写入 csgo_feel.slots.ini`

