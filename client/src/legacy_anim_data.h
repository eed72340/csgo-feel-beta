// 由 tools/legacy_anim/extract.py 生成，勿手改。
// 数据来源：本地 CS:GO legacy csgo/pak01_dir.vpk 的 models/weapons/v_*.mdl，
//           取 ACT_VM_DRAW 序列的 numframes 与 fps。
// sec = (numframes - 1) / fps，是首帧到末帧跨距，不是可开火时间。
#pragma once

#include <cstdint>
#include <cstddef>

namespace feel
{
namespace legacy
{
struct DrawAnim
{
    uint16_t itemDefIndex;
    uint16_t numframes;
    float fps;
    float sec;
};

inline constexpr DrawAnim kDrawAnims[41] = {
    {1, 31, 30.0f, 1.000f}, // v_pist_deagle Desert Eagle
    {2, 31, 30.0f, 1.000f}, // v_pist_elite Dual Berettas
    {3, 31, 30.0f, 1.000f}, // v_pist_fiveseven Five-SeveN
    {4, 34, 30.0f, 1.100f}, // v_pist_glock18 Glock-18
    {7, 31, 30.0f, 1.000f}, // v_rif_ak47 AK-47
    {8, 36, 30.0f, 1.167f}, // v_rif_aug AUG
    {9, 31, 24.0f, 1.250f}, // v_snip_awp AWP
    {10, 31, 30.0f, 1.000f}, // v_rif_famas FAMAS
    {11, 31, 30.0f, 1.000f}, // v_snip_g3sg1 G3SG1
    {13, 34, 30.0f, 1.100f}, // v_rif_galilar Galil AR
    {14, 34, 30.0f, 1.100f}, // v_mach_m249para M249
    {16, 35, 30.0f, 1.133f}, // v_rif_m4a1 M4A4
    {17, 31, 30.0f, 1.000f}, // v_smg_mac10 MAC-10
    {19, 31, 30.0f, 1.000f}, // v_smg_p90 P90
    {23, 36, 35.0f, 1.000f}, // v_smg_mp5sd MP5-SD
    {24, 31, 30.0f, 1.000f}, // v_smg_ump45 UMP-45
    {25, 31, 30.0f, 1.000f}, // v_shot_xm1014 XM1014
    {26, 34, 30.0f, 1.100f}, // v_smg_bizon PP-Bizon
    {27, 31, 30.0f, 1.000f}, // v_shot_mag7 MAG-7
    {28, 34, 30.0f, 1.100f}, // v_mach_negev Negev
    {29, 31, 30.0f, 1.000f}, // v_shot_sawedoff Sawed-Off
    {30, 31, 30.0f, 1.000f}, // v_pist_tec9 Tec-9
    {32, 31, 30.0f, 1.000f}, // v_pist_hkp2000 P2000
    {33, 31, 30.0f, 1.000f}, // v_smg_mp7 MP7
    {34, 37, 30.0f, 1.200f}, // v_smg_mp9 MP9
    {35, 31, 30.0f, 1.000f}, // v_shot_nova Nova
    {36, 31, 30.0f, 1.000f}, // v_pist_p250 P250
    {37, 31, 30.0f, 1.000f}, // v_snip_scar20 SCAR-20
    {38, 31, 30.0f, 1.000f}, // v_rif_sg556 SG 553
    {39, 31, 30.0f, 1.000f}, // v_snip_ssg08 SSG 08
    {42, 31, 30.0f, 1.000f}, // v_ct_knife_anim Knife (CT)
    {43, 31, 30.0f, 1.000f}, // v_eq_flashbang Flashbang
    {44, 31, 30.0f, 1.000f}, // v_eq_fraggrenade HE Grenade
    {45, 31, 30.0f, 1.000f}, // v_eq_smokegrenade Smoke Grenade
    {46, 31, 30.0f, 1.000f}, // v_eq_molotov Molotov
    {47, 31, 30.0f, 1.000f}, // v_eq_decoy Decoy
    {48, 31, 30.0f, 1.000f}, // v_eq_incendiarygrenade Incendiary
    {59, 31, 30.0f, 1.000f}, // v_t_knife_anim Knife (T)
    {60, 35, 30.0f, 1.133f}, // v_rif_m4a1_s M4A1-S
    {63, 56, 30.0f, 1.833f}, // v_pist_cz_75 CZ75-Auto
    {64, 36, 30.0f, 1.167f}, // v_pist_revolver R8 Revolver
};

inline constexpr std::size_t kDrawAnimCount = 41;
} // namespace legacy
} // namespace feel
