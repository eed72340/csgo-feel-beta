#include "weapon_catalog.h"

#include "legacy_anim_data.h"

namespace feel
{
namespace
{
// 本地 CS:GO legacy（csgo/pak01_dir.vpk）里各武器 v_*.mdl 的 ACT_VM_DRAW 序列：
//   sec = (numframes - 1) / fps，表示首帧至末帧，不是可开火时间。
//   按类别取样本中位数；仅计入有一个 ACT_VM_DRAW 的模型。
//   C4 本次未测，保留原默认值。
//
// amount 以步枪模型包围盒高度（21.78 单位）为基准，按同类中位数等比缩放，
// 步枪固定 0.55（与原 ini 默认值一致），再夹到 [0.35, 0.75]。
// 这是几何代理，不是骨骼位移的逐帧复刻；!feel test 可以实测后写 ini 覆盖。
constexpr SwitchProfile kBuiltin[10] = {
    /* Unknown */ {0.55f, 0.35f, 0.0f},
    /* Rifle   */ {0.55f, 1.10f, 0.0f},
    /* Smg     */ {0.49f, 1.00f, 0.0f},
    /* Pistol  */ {0.47f, 1.00f, 0.0f},
    /* Sniper  */ {0.61f, 1.00f, 0.0f},
    /* Shotgun */ {0.48f, 1.00f, 0.0f},
    /* Lmg     */ {0.65f, 1.10f, 0.0f},
    /* Knife   */ {0.58f, 1.00f, 0.0f},
    /* Grenade */ {0.50f, 1.00f, 0.0f},
    /* C4      */ {0.52f, 1.03f, 0.0f},
};
} // namespace

WeaponClass ClassifyWeapon(uint16_t itemDefIndex)
{
    if (itemDefIndex == 0 || itemDefIndex == 0xFFFF) return WeaponClass::Unknown;

    // 刀具：默认刀 42 / 59，饰品刀在 500 段（当前最高约 526）。
    // 上界必须收住：读到脏偏移时任意大数不能被分类成刀。
    if ((itemDefIndex >= 500 && itemDefIndex <= 600) || itemDefIndex == 42 ||
        itemDefIndex == 59)
        return WeaponClass::Knife;

    if (itemDefIndex >= 43 && itemDefIndex <= 48) return WeaponClass::Grenade;
    if (itemDefIndex == 49) return WeaponClass::C4;

    switch (itemDefIndex)
    {
    // 狙击：AWP / G3SG1 / SCAR-20 / SSG 08
    // 索引以 CS2 scripts/items/items_game.txt 为准（见 tools/legacy_anim/check_items_game.py）：
    //   9=awp 11=g3sg1 38=scar20 40=ssg08
    case 9: case 11: case 38: case 40:
        return WeaponClass::Sniper;
    // 霰弹：XM1014 / MAG-7 / Sawed-Off / Nova
    case 25: case 27: case 29: case 35:
        return WeaponClass::Shotgun;
    // 机枪：M249 / Negev
    case 14: case 28:
        return WeaponClass::Lmg;
    // 冲锋枪：MAC-10 / P90 / MP5-SD / UMP-45 / PP-Bizon / MP7 / MP9
    case 17: case 19: case 23: case 24: case 26: case 33: case 34:
        return WeaponClass::Smg;
    // 手枪：沙鹰 / 双枪 / 57 / 格洛克 / Tec-9 / P2000 / P250 / USP-S / CZ75 / R8
    case 1: case 2: case 3: case 4: case 30: case 32: case 36:
    case 61: case 63: case 64:
        return WeaponClass::Pistol;
    // 步枪：AK / AUG / FAMAS / Galil / M4A4 / SG553 / M4A1-S
    //   39=sg556（SG 553）归步枪，不是狙击。
    case 7: case 8: case 10: case 13: case 16: case 39: case 60:
        return WeaponClass::Rifle;
    case 31: // Zeus x27：没有弹匣，也不给枪口上扬
    default:
        return WeaponClass::Unknown;
    }
}

bool WeaponClassShoots(WeaponClass cls)
{
    switch (cls)
    {
    case WeaponClass::Rifle:
    case WeaponClass::Smg:
    case WeaponClass::Pistol:
    case WeaponClass::Sniper:
    case WeaponClass::Shotgun:
    case WeaponClass::Lmg:
        return true;
    default:
        return false;
    }
}

WeaponCatalog::WeaponCatalog()
{
    for (int i = 0; i < kClassCount; ++i)
    {
        builtin[i] = kBuiltin[i];
        byClass[i] = fallback;
    }
}

void WeaponCatalog::SetDefault(const SwitchProfile& profile)
{
    fallback = profile;
    defaultExplicit = true;
}

void WeaponCatalog::SetClass(WeaponClass cls, const SwitchProfile& profile)
{
    int index = static_cast<int>(cls);
    if (index >= 0 && index < kClassCount)
    {
        byClass[index] = profile;
        classSet[index] = true;
    }
}

bool WeaponCatalog::SetAnim(uint32_t hash, const SwitchProfile& profile)
{
    if (hash == 0) return false;
    if (animCount >= kAnimOverrides) return false;
    byAnim[animCount].hash = hash;
    byAnim[animCount].profile = profile;
    ++animCount;
    return true;
}

SwitchProfile WeaponCatalog::Builtin(WeaponClass cls) const
{
    int index = static_cast<int>(cls);
    if (index < 0 || index >= kClassCount) index = static_cast<int>(WeaponClass::Unknown);
    return builtin[index];
}

bool WeaponCatalog::TryGetLegacyDraw(uint16_t itemDefIndex, float& sec)
{
    // kDrawAnims 按 itemDefIndex 升序生成（见 tools/legacy_anim/extract.py），用二分查找。
    std::size_t lo = 0;
    std::size_t hi = legacy::kDrawAnimCount;
    while (lo < hi)
    {
        const std::size_t mid = lo + (hi - lo) / 2;
        const legacy::DrawAnim& e = legacy::kDrawAnims[mid];
        if (e.itemDefIndex == itemDefIndex)
        {
            sec = e.sec;
            return true;
        }
        if (e.itemDefIndex < itemDefIndex) lo = mid + 1;
        else hi = mid;
    }
    return false;
}

SwitchProfile WeaponCatalog::Get(uint32_t classId, uint32_t animHash) const
{
    return Get(classId, animHash, 0);
}

SwitchProfile WeaponCatalog::Get(uint32_t classId, uint32_t animHash, uint16_t itemDefIndex) const
{
    if (animHash != 0)
    {
        for (int i = 0; i < animCount; ++i)
            if (byAnim[i].hash == animHash) return byAnim[i].profile;
    }

    const bool known = classId < static_cast<uint32_t>(kClassCount);

    // ini 逐类覆盖最贴近「这把武器」。
    if (known && classSet[classId]) return byClass[classId];

    // 用户显式写了全局值，就按用户的来（哪怕内置基准更有针对性）。
    if (defaultExplicit) return fallback;

    // 什么都没写：用按 legacy 实测整理的内置逐类基准，
    // duration 若有该武器自己的 ACT_VM_DRAW 实测值就用它。
    if (known)
    {
        SwitchProfile p = builtin[classId];
        float sec = 0.0f;
        if (itemDefIndex != 0 && TryGetLegacyDraw(itemDefIndex, sec) && sec > 0.0f)
            p.duration = sec;
        return p;
    }

    // 分类未知但能识别出具体武器时，仍然给出它的真实 draw 时长。
    if (itemDefIndex != 0)
    {
        float sec = 0.0f;
        if (TryGetLegacyDraw(itemDefIndex, sec) && sec > 0.0f)
        {
            SwitchProfile p = fallback;
            p.duration = sec;
            return p;
        }
    }

    return fallback;
}

bool WeaponCatalog::TryGetClass(WeaponClass cls, SwitchProfile& out) const
{
    int index = static_cast<int>(cls);
    if (index < 0 || index >= kClassCount || !classSet[index]) return false;
    out = byClass[index];
    return true;
}
} // namespace feel
