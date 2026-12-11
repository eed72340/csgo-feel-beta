# client.dll 版本适配（真机标定流程）

## 先说结论：只有 kProfiles 是权威

`client/src/game_state.cpp` 的 `kProfiles` 里每个 build 一行，记录：

- 本地 pawn handle 全局 RVA
- entity system 全局 RVA
- 11 个字段偏移
- 一份「已知不可信字段」位掩码（`kUntrustLifeState` / `kUntrustFlags` / `kUntrustInReload`）

**schema 不是权威。** 实测这个 build 里：

- 文件 schema 说 `m_pWeaponServices = 0x100`，运行期 schema 解析出 `0x120`，真机布局是 **0x12F0**；
- 文件 schema 说 `m_angEyeAngles = 0x35B8`，真机是 **0x13A8**；
- 文件 schema 说 `m_iClip1 = 0x1924`，真机是 **0x1928**；
- `m_iItemDefinitionIndex` 的组合路径（0x1288+0x48+0x1B8）也不成立，真机是 **0x149A**。

原因是 schema 里同名不同类的条目很多（客户端类 / 服务端类 / 其它实体类），
按名字匹配无法区分。因此：

- 已验证的 build：字段一律用 kProfiles，schema 只用来打「不一致」日志（现在已经会打）；
- 未验证的 build：schema 给一个初值，运行期再用类名/数值自证；
- 两个全局（handle / entity system）**schema 里根本没有**，只能真机反查。

> 早期版本试过「从引擎解析器的机器码签名里读两个全局」。这个方案已被真机证伪：
> 签名把寄存器分配绑死了，命中的是另一个子系统的同类解析器，
> 解出的 handle 全局在对局里恒为 `0xFFFFFFFF`。相关代码与测试已删除，不要再加回来。

## 已验证 build

| TimeDateStamp | SizeOfImage | pawn handle | entity system | eyeAngles | velocity | services | activeWeapon | itemDef | clip |
| --- | --- | --- | --- | --- | --- | --- | --- | --- | --- |
| `0x6AE91E98` | `0x29A2000` | `0x223CA50` | `0x2373BF0` | `0x3588` | `0x3F4` | `0x100` | `0x48` | `0x1488` | `0x1924` |
| `0x6B171503` | `0x2996000` | `0x2233820` | `0x2368860` | `0x13A8` | `0x3F4` | `0x12F0` | `0x60` | `0x149A` | `0x1928` |

`0x6B171503` 的备注：

- lifeState / flags / inReload 没找到可信偏移 → 标为不可信；
  `GameStateRead` 会用 `|vz|` 判落地、用弹匣下降判开火，而不是整帧丢弃。
- `m_pWeaponServices` 还有一个运行期兜底：`FindWeaponServices()` 会扫 pawn 的指针槽，
  用 RTTI 类名 `CCSPlayer_WeaponServices` 自证，不依赖任何写死偏移。

## 新 build 的标定步骤（真机，约 10 分钟）

1. 起离线对局（必须是 `-insecure`）：
   ```
   cs2.exe -insecure -condebug -console +map de_dust2 +sv_lan 1
   ```
2. 先跑离线工具看 schema 字段（只作参考）：
   ```
   .\client\host\build-schema-probe.ps1
   .\client\build\schema-probe.exe "<CS2>\game\csgo\bin\win64\client.dll"
   ```
3. 用外部读取器（Python/ctypes + ReadProcessMemory）依次确定：
   - **entity system**：先在 `.data` 里找「被大量 handle 解析函数共同读取的 chunk 表指针」；
     验证方法：按 `index>>9` 取 chunk、`(index&0x1FF)*0x70` 取 entry，`entry+0x10` 应等于 handle；
   - **本地 pawn handle**：在 `.data` 里找能解析成 `C_CSPlayerPawn`（RTTI 类名）的 dword；
     再确认它旁边有「同时读它与 entity 全局」的 getter；
   - **services**：扫 pawn 的 8 字节对齐指针槽，RTTI 类名包含 `WeaponServices`；
   - **activeWeapon**：按 `3`（刀）/`2`（手枪）切枪，看 services 里哪个 dword 跟着换；
   - **itemDef / clip**：读武器对象，`C_WeaponHKP2000` 的 itemDef 应为 61、clip 应为 12，
     `C_Knife` 的 itemDef 42、clip -1 —— 用这两组值交叉验证偏移；
   - **eyeAngles**：切前台后发一次相对鼠标位移（如 +300px），前后快照 pawn，
     找 yaw 精确变化 `dx*0.022*sensitivity` 的 float 三元组（roll 必须恒为 0）；
   - **velocity**：按住 `W` 一秒，找从 0 变成 ~250 的 float 三元组（注意与 eyeAngles 区分）。
4. 把结果写进 `kProfiles` 新增一行，并更新 `client/host/schema-probe.cpp` 的基准值。
5. 重新编译注入，确认日志出现：
   ```
   [state] 本地全局取自 build 表：handle @0x…，entity system @0x…
   [state] 本地状态首次有效：speed=… yaw=… weapon=… itemDef=… clip=… grounded=…
   ```
   且没有 `本地全局形状校验失败` / `本地状态读取失败`。
6. 跑 `tests/run.ps1`。

## 运行期保护

- pawn 换人时做 RTTI 类名自证；连续 3 次类名不符 → 停用本地状态（除非显式放行）。
- 武器服务对象每次换 pawn 重新自证；缓存偏移失效会自动重扫。
- 不可信字段（lifeState/flags/inReload）按位掩码跳过，用等价量替代。
- 所有读值仍有范围检查（velocity 有限且 <10000、pitch ∈ [-90,90]、itemDef ≤ 2000、clip ∈ [-1,10000]）。

## `allow_unverified_build`

含义：自动解析/类名自证失败时也强行启用本地状态。默认 `0`。
只有你自己刚在真机上确认过偏移时才设为 `1`；它不解决偏移错误，只是不拦你。
