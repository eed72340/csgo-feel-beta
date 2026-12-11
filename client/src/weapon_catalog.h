#pragma once

#include <cstdint>
#include <cstddef>

namespace feel
{
// 武器分类编号，必须与服务端 FeelWeaponClass 一一对应。
enum class WeaponClass : uint32_t
{
    Unknown = 0,
    Rifle = 1,
    Smg = 2,
    Pistol = 3,
    Sniper = 4,
    Shotgun = 5,
    Lmg = 6,
    Knife = 7,
    Grenade = 8,
    C4 = 9
};

// 切枪合成参数。
//
// amount   = 枪模下沉深度（viewmodel_offset 单位）
// duration = 整段动画时长（秒）；服务端能给出真实 deploy 剩余时间时，会用它重定时
// lateral  = 可选的水平偏移（0 = 不做左右摆动，避免凭空加戏）
struct SwitchProfile
{
    float amount = 0.55f;
    float duration = 0.35f;
    float lateral = 0.0f;
};

// item definition index -> 武器分类（本地直读 m_iItemDefinitionIndex 后使用）。
WeaponClass ClassifyWeapon(uint16_t itemDefIndex);

// 是否会消耗弹匣、需要枪口上扬。刀 / 投掷物 / C4 / 电击枪返回 false。
bool WeaponClassShoots(WeaponClass cls);

// 逐武器 profile 目录。
//
// 取值优先级（从高到低）：
//   1. switch_*_<animHash>      动画类名哈希（最精确）
//   2. switch_*_<class>         ini 里逐类覆盖
//   3. switch_*_default / qieqiang_amount/time    ini 全局覆盖
//   4. 内置逐类基准             BuildDefaults()
//
// 内置基准来自本地 CS:GO legacy 的 `ACT_VM_DRAW` 序列实测：
//   duration = (numframes - 1) / fps（同类武器取中位数，见 tests/weapon_catalog_test.cpp）
//   amount   = 以步枪模型高度为 1.0，按同类武器包围盒高度归一化后换算到 offset
// 它只是「ini 没写」时的起点；实测数据可用 !feel test 重新采集后写进 ini 覆盖。
//
// 逐武器时长
// ----------
// 类的中位数会把同一类里差别很大的武器抹平：CZ75 的 draw 是 1.833s，AWP 是
// 1.250s（24fps），而手枪类中位数是 1.000s。所以再叠一层逐武器表：
//   client/src/legacy_anim_data.h（由 tools/legacy_anim/extract.py 从本地
//   csgo/pak01_dir.vpk 的 v_*.mdl 生成，41 把武器，含 numframes/fps/sec）
// 只有 duration 用逐武器值；amount 仍用逐类基准——包围盒高度受姿势影响太大
// （MP5-SD 77 vs MP9 21.7），当「下沉深度」代理会引入噪声。
//
// 运行期只做查表，不会分配内存，适合在 2ms 工作线程里调用。
struct WeaponCatalog
{
    static constexpr int kClassCount = 10;
    static constexpr int kAnimOverrides = 8;

    SwitchProfile fallback{};
    SwitchProfile builtin[kClassCount]{};
    SwitchProfile byClass[kClassCount]{};
    bool classSet[kClassCount]{};
    bool defaultExplicit = false;
    struct AnimOverride
    {
        uint32_t hash = 0;
        SwitchProfile profile{};
    };
    AnimOverride byAnim[kAnimOverrides]{};
    int animCount = 0;

    WeaponCatalog();

    void SetDefault(const SwitchProfile& profile);
    // 只改「未知类」的回退值，不设置 defaultExplicit：
    // 旧 ini 的 qieqiang_amount/time 属于这一层，不能因此抹掉逐武器实测时长。
    void SetFallback(const SwitchProfile& profile) { fallback = profile; }
    void SetClass(WeaponClass cls, const SwitchProfile& profile);
    bool SetAnim(uint32_t hash, const SwitchProfile& profile);

    // 内置逐类基准（不受 ini 影响）。
    SwitchProfile Builtin(WeaponClass cls) const;

    SwitchProfile Get(uint32_t classId, uint32_t animHash) const;

    // 带 itemDefIndex 的版本：没有 ini 覆盖时，duration 用该武器自己的
    // legacy ACT_VM_DRAW 实测值，amount 仍取逐类基准。
    SwitchProfile Get(uint32_t classId, uint32_t animHash, uint16_t itemDefIndex) const;

    // 查逐武器 legacy draw 时长；没数据返回 false。
    static bool TryGetLegacyDraw(uint16_t itemDefIndex, float& sec);

    // 类是否被 ini 显式配置过。
    bool TryGetClass(WeaponClass cls, SwitchProfile& out) const;

    // 当前全局 default（可能是内置的 0.55/0.35，也可能是 ini 写入的）。
    const SwitchProfile& Default() const { return fallback; }
};
} // namespace feel
