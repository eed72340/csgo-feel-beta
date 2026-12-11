#include "../client/src/weapon_catalog.h"
#include <cmath>
#include <cstdio>

static bool Near(float a, float b) { return std::fabs(a - b) < 1e-4f; }

int main()
{
    // 1. 没有任何 ini 配置时，按 legacy draw 实测的内置逐类基准生效。
    feel::WeaponCatalog c;
    struct Expect { feel::WeaponClass cls; float amount; float duration; };
    const Expect expected[] = {
        {feel::WeaponClass::Rifle, 0.55f, (34 - 1) / 30.0f},
        {feel::WeaponClass::Smg, 0.49f, (31 - 1) / 30.0f},
        {feel::WeaponClass::Pistol, 0.47f, (31 - 1) / 30.0f},
        {feel::WeaponClass::Sniper, 0.61f, (31 - 1) / 30.0f},
        {feel::WeaponClass::Shotgun, 0.48f, (31 - 1) / 30.0f},
        {feel::WeaponClass::Lmg, 0.65f, (34 - 1) / 30.0f},
        {feel::WeaponClass::Knife, 0.58f, (31 - 1) / 30.0f},
        {feel::WeaponClass::Grenade, 0.50f, (31 - 1) / 30.0f},
        {feel::WeaponClass::C4, 0.52f, 1.03f},
    };
    for (const auto& e : expected)
    {
        feel::SwitchProfile p = c.Get(static_cast<uint32_t>(e.cls), 0);
        if (!Near(p.amount, e.amount) || !Near(p.duration, e.duration)) return 1;
        if (p.amount < 0.35f || p.amount > 0.75f) return 2;
        if (p.duration < 1.0f || p.duration > 1.2f) return 3;
    }

    // 2. 未知 / 越界分类回退到全局默认。
    if (!Near(c.Get(0, 0).amount, 0.55f) || !Near(c.Get(0, 0).duration, 0.35f)) return 4;
    if (!Near(c.Get(99, 0).amount, 0.55f)) return 5;

    // 3. ini 逐类覆盖：只改指定字段，另一项保持内置基准。
    // SetClass 需要完整 profile，调用方（bob_apply）会从 Get() 出发只改一项。
    feel::SwitchProfile base = c.Get(static_cast<uint32_t>(feel::WeaponClass::Pistol), 0);
    base.amount = 0.42f;
    c.SetClass(feel::WeaponClass::Pistol, base);
    feel::SwitchProfile got = c.Get(static_cast<uint32_t>(feel::WeaponClass::Pistol), 0);
    if (!Near(got.amount, 0.42f) || !Near(got.duration, (31 - 1) / 30.0f)) return 6;
    feel::SwitchProfile out;
    if (!c.TryGetClass(feel::WeaponClass::Pistol, out)) return 7;
    if (c.TryGetClass(feel::WeaponClass::Rifle, out)) return 8;

    // 4. ini 全局默认覆盖内置基准（用户显式写了就听用户的）。
    feel::WeaponCatalog d;
    feel::SwitchProfile global;
    global.amount = 0.70f;
    global.duration = 0.40f;
    d.SetDefault(global);
    got = d.Get(static_cast<uint32_t>(feel::WeaponClass::Rifle), 0);
    if (!Near(got.amount, 0.70f) || !Near(got.duration, 0.40f)) return 9;

    // 5. 逐类覆盖优先于全局默认。
    feel::SwitchProfile rifle = d.Get(static_cast<uint32_t>(feel::WeaponClass::Rifle), 0);
    rifle.amount = 0.30f;
    d.SetClass(feel::WeaponClass::Rifle, rifle);
    got = d.Get(static_cast<uint32_t>(feel::WeaponClass::Rifle), 0);
    if (!Near(got.amount, 0.30f) || !Near(got.duration, 0.40f)) return 10;

    // 6. 动画哈希覆盖优先于武器分类。
    feel::SwitchProfile anim;
    anim.amount = 0.20f;
    anim.duration = 0.25f;
    if (!d.SetAnim(0x1234u, anim)) return 11;
    got = d.Get(static_cast<uint32_t>(feel::WeaponClass::Rifle), 0x1234u);
    if (!Near(got.amount, 0.20f) || !Near(got.duration, 0.25f)) return 12;
    // 哈希 0 不接受（会被当成「没有覆盖」）。
    if (d.SetAnim(0, anim)) return 13;

    // 7. 未命中动画哈希时继续按分类查。
    got = d.Get(static_cast<uint32_t>(feel::WeaponClass::Smg), 0x9999u);
    if (!Near(got.amount, 0.70f)) return 14;

    // 8. 覆盖表容量固定，超出返回 false，不越界。
    for (int i = 0; i < feel::WeaponCatalog::kAnimOverrides - 1; ++i)
        if (!d.SetAnim(0x5000u + static_cast<uint32_t>(i), anim)) return 15;
    if (d.SetAnim(0x6000u, anim)) return 16;

    // 9. 本地直读的 item definition index -> 分类。
    using feel::ClassifyWeapon;
    using feel::WeaponClass;
    if (ClassifyWeapon(7) != WeaponClass::Rifle) return 17;    // AK-47
    if (ClassifyWeapon(60) != WeaponClass::Rifle) return 18;   // M4A1-S
    if (ClassifyWeapon(9) != WeaponClass::Sniper) return 19;   // AWP
    if (ClassifyWeapon(11) != WeaponClass::Sniper) return 20;  // G3SG1
    if (ClassifyWeapon(25) != WeaponClass::Shotgun) return 21; // XM1014
    if (ClassifyWeapon(28) != WeaponClass::Lmg) return 22;     // Negev
    if (ClassifyWeapon(17) != WeaponClass::Smg) return 23;     // MAC-10
    if (ClassifyWeapon(23) != WeaponClass::Smg) return 24;     // MP5-SD
    if (ClassifyWeapon(4) != WeaponClass::Pistol) return 25;   // Glock-18
    if (ClassifyWeapon(61) != WeaponClass::Pistol) return 26;  // USP-S
    if (ClassifyWeapon(63) != WeaponClass::Pistol) return 27;  // CZ75-Auto
    if (ClassifyWeapon(64) != WeaponClass::Pistol) return 28;  // R8 Revolver
    if (ClassifyWeapon(42) != WeaponClass::Knife) return 29;
    if (ClassifyWeapon(59) != WeaponClass::Knife) return 30;
    if (ClassifyWeapon(500) != WeaponClass::Knife) return 31;
    if (ClassifyWeapon(1000) != WeaponClass::Unknown) return 50; // 脏偏移不能误判成刀
    if (ClassifyWeapon(43) != WeaponClass::Grenade) return 32;
    if (ClassifyWeapon(49) != WeaponClass::C4) return 33;
    if (ClassifyWeapon(31) != WeaponClass::Unknown) return 34; // Zeus：不给后坐
    if (ClassifyWeapon(0) != WeaponClass::Unknown) return 35;
    if (!feel::WeaponClassShoots(WeaponClass::Rifle)) return 36;
    if (!feel::WeaponClassShoots(WeaponClass::Pistol)) return 37;
    if (feel::WeaponClassShoots(WeaponClass::Knife)) return 38;
    if (feel::WeaponClassShoots(WeaponClass::Grenade)) return 39;

    // 10. 逐武器 legacy ACT_VM_DRAW 时长：没有 ini 覆盖时，duration 用该武器自己的值，
    //     amount 仍取逐类基准。数值来自 client/src/legacy_anim_data.h（由
    //     tools/legacy_anim/extract.py 从本地 CS:GO legacy VPK 生成）。
    struct PerWeapon { uint16_t itemDef; feel::WeaponClass cls; float sec; };
    const PerWeapon perWeapon[] = {
        {7, WeaponClass::Rifle, 1.000f},    // AK-47   31f@30
        {16, WeaponClass::Rifle, 1.133f},   // M4A4    35f@30
        {60, WeaponClass::Rifle, 1.133f},   // M4A1-S  35f@30
        {9, WeaponClass::Sniper, 1.250f},   // AWP     31f@24
        {34, WeaponClass::Smg, 1.200f},     // MP9     37f@30
        {63, WeaponClass::Pistol, 1.833f},  // CZ75    56f@30
        {64, WeaponClass::Pistol, 1.167f},  // R8      36f@30
        {25, WeaponClass::Shotgun, 1.000f}, // XM1014  31f@30
        {42, WeaponClass::Knife, 1.000f},   // CT 刀   31f@30
        {44, WeaponClass::Grenade, 1.000f}, // HE      31f@30
    };
    feel::WeaponCatalog w;
    for (const auto& e : perWeapon)
    {
        const uint32_t cls = static_cast<uint32_t>(e.cls);
        const feel::SwitchProfile p = w.Get(cls, 0, e.itemDef);
        if (!Near(p.duration, e.sec)) return 40;
        // amount 仍逐类基准。
        if (!Near(p.amount, w.Builtin(e.cls).amount)) return 41;
    }

    // 10b. 烟幕弹（45）走 Grenade 类。
    if (!Near(w.Get(static_cast<uint32_t>(WeaponClass::Grenade), 0, 45).duration, 1.000f)) return 42;
    // 没数据的武器（C4=49 / USP-S=61）退回逐类基准。
    if (!Near(w.Get(static_cast<uint32_t>(WeaponClass::C4), 0, 49).duration, 1.03f)) return 43;
    if (!Near(w.Get(static_cast<uint32_t>(WeaponClass::Pistol), 0, 61).duration,
              w.Builtin(WeaponClass::Pistol).duration)) return 44;
    // itemDefIndex = 0 时行为与两参版本完全一致。
    if (!Near(w.Get(static_cast<uint32_t>(WeaponClass::Rifle), 0, 0).duration,
              w.Get(static_cast<uint32_t>(WeaponClass::Rifle), 0).duration)) return 45;

    // 10c. ini 逐类覆盖优先于逐武器实测。
    feel::SwitchProfile rif = w.Get(static_cast<uint32_t>(WeaponClass::Rifle), 0, 7);
    rif.duration = 0.50f;
    w.SetClass(WeaponClass::Rifle, rif);
    if (!Near(w.Get(static_cast<uint32_t>(WeaponClass::Rifle), 0, 7).duration, 0.50f)) return 46;
    // 10d. 全局 default 显式写入时也优先于逐武器实测。
    feel::WeaponCatalog g;
    feel::SwitchProfile gd;
    gd.amount = 0.60f;
    gd.duration = 0.30f;
    g.SetDefault(gd);
    if (!Near(g.Get(static_cast<uint32_t>(WeaponClass::Sniper), 0, 9).duration, 0.30f)) return 47;
    // 10e. 动画哈希优先级最高，逐武器也盖不过它。
    feel::SwitchProfile an;
    an.amount = 0.10f;
    an.duration = 0.20f;
    if (!g.SetAnim(0x7777u, an)) return 48;
    if (!Near(g.Get(static_cast<uint32_t>(WeaponClass::Sniper), 0x7777u, 9).duration, 0.20f)) return 49;

    std::puts("PASS: weapon catalog builtin/global/class/anim priority, bounds, local classification, per-weapon legacy duration");
    return 0;
}
