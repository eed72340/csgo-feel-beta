#include "recoil_hook.h"

#include <cmath>

#include "log.h"
#include "view_offset.h"

namespace feel::recoil
{
namespace
{
Settings g_settings{};
bool g_active = false;
Punch g_punch{};
int g_zigzag = 1;
Punch g_engine{};
bool g_engineLive = false;
float g_tracking = 1.0f;

float Clamp(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}

// 逐类竖直后坐比例：以步枪为 1.0（CS:GO 的实际比值：SMG ≈0.72、手枪 ≈0.62、
// 狙击 ≈1.4、霰弹 ≈1.1、机枪 ≈0.95）。不追求逐枪数值，只保证排序与量级。
float ClassScale(feel::WeaponClass cls)
{
    switch (cls)
    {
    case feel::WeaponClass::Rifle: return 1.0f;
    case feel::WeaponClass::Smg: return 0.72f;
    case feel::WeaponClass::Pistol: return 0.62f;
    case feel::WeaponClass::Sniper: return 1.40f;
    case feel::WeaponClass::Shotgun: return 1.10f;
    case feel::WeaponClass::Lmg: return 0.95f;
    default: return 0.0f;
    }
}

void Publish()
{
    // punch.pitch 为负（视角上抬），补偿要往下压 -> 取反后加上去。
    // 引擎值在线时用引擎值（并乘 view_recoil_tracking），否则用本地模型。
    const float compensation = Clamp(g_settings.compensation, 0.0f, 1.5f);
    const Punch& source = g_engineLive ? g_engine : g_punch;
    const float tracking = g_engineLive ? Clamp(g_tracking, 0.0f, 1.5f) : 1.0f;
    view::Set(view::Slot::Recoil, -source.pitch * compensation * tracking,
              -source.yaw * compensation * tracking, 0.0f);
}

} // namespace

bool Start(const Settings& settings)
{
    g_settings = settings;
    g_active = settings.enabled;
    g_punch = Punch{};
    g_zigzag = 1;
    Publish();
    if (g_active)
    {
        Log("[recoil] 后坐模型启用：compensation=%.2f decay=%.1f perShotPitch=%.2f",
            settings.compensation, settings.punchDecay, settings.perShotPitch);
    }
    return g_active;
}

void Stop()
{
    g_active = false;
    g_punch = Punch{};
    view::Set(view::Slot::Recoil, 0.0f, 0.0f, 0.0f);
}

bool Active() { return g_active; }

void OnShot(WeaponClass cls)
{
    if (!g_active)
    {
        return;
    }
    const float scale = ClassScale(cls);
    if (scale <= 0.0f)
    {
        return;
    }
    g_punch.pitch -= g_settings.perShotPitch * scale;
    g_punch.yaw += g_settings.perShotYaw * scale * static_cast<float>(g_zigzag);
    g_zigzag = -g_zigzag;
    g_punch.pitch = Clamp(g_punch.pitch, -g_settings.maxDeg, g_settings.maxDeg);
    g_punch.yaw = Clamp(g_punch.yaw, -g_settings.maxDeg, g_settings.maxDeg);
    ++g_punch.shots;
    Publish();
}

void Tick(float dtSeconds)
{
    if (!g_active)
    {
        return;
    }
    if (dtSeconds <= 0.0f)
    {
        return;
    }
    dtSeconds = Clamp(dtSeconds, 0.0f, 0.05f);
    if (g_engineLive)
    {
        // 引擎自己会衰减 punch，这里不重复衰减，只同步到视角槽
        Publish();
        return;
    }
    const float factor = std::exp(-g_settings.punchDecay * dtSeconds);
    g_punch.pitch *= factor;
    g_punch.yaw *= factor;
    if (std::fabs(g_punch.pitch) < 0.01f && std::fabs(g_punch.yaw) < 0.01f)
    {
        g_punch.pitch = 0.0f;
        g_punch.yaw = 0.0f;
    }
    Publish();
}

void FeedEnginePunch(float pitch, float yaw, bool live)
{
    g_engineLive = live;
    if (live)
    {
        g_engine.pitch = pitch;
        g_engine.yaw = yaw;
    }
    if (g_active)
    {
        Publish();
    }
}

void SetEngineTracking(float tracking)
{
    g_tracking = tracking;
    if (g_active && g_engineLive)
    {
        Publish();
    }
}

bool EngineLive() { return g_engineLive; }

const Punch& Current() { return g_engineLive ? g_engine : g_punch; }
float Pitch() { return g_punch.pitch; }
float Yaw() { return g_punch.yaw; }

} // namespace feel::recoil
