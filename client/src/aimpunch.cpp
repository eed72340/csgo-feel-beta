#include "aimpunch.h"

#include <cmath>

#include "hook_engine.h"
#include "log.h"
#include "recoil_hook.h"
#include "telemetry.h"

namespace feel::punch
{
namespace
{
Settings g_settings{};
bool g_active = false;
Angles g_angles{};
Source g_source = Source::None;
Source g_lastLogged = Source::None;

bool Finite2(float a, float b, float limit)
{
    return std::isfinite(a) && std::isfinite(b) && std::fabs(a) <= limit && std::fabs(b) <= limit;
}

// A. 共享内存（服务端读到的引擎值）
bool TryTelemetry(float limit)
{
    if (!g_settings.useTelemetry)
    {
        return false;
    }
    feel::Telemetry snapshot{};
    if (!feel::ReadTelemetry(snapshot))
    {
        return false;
    }
    if ((snapshot.punchFlags & feel::kPunchLive) == 0)
    {
        return false;
    }
    if (!Finite2(snapshot.punchPitch, snapshot.punchYaw, limit))
    {
        return false;
    }
    g_angles.pitch = snapshot.punchPitch;
    g_angles.yaw = snapshot.punchYaw;
    g_source = Source::Telemetry;
    return true;
}

// B. 客户端直读（偏移必须由使用者确认）
bool TryEngine(uintptr_t pawn, float limit)
{
    if (!pawn || g_settings.pawnPunchOffset == 0)
    {
        return false;
    }
    float values[2] = {0.0f, 0.0f};
    if (!hook::ReadBytes(pawn + g_settings.pawnPunchOffset, values, sizeof(values)))
    {
        return false;
    }
    if (!Finite2(values[0], values[1], limit))
    {
        return false;
    }
    g_angles.pitch = values[0];
    g_angles.yaw = values[1];
    g_source = Source::Engine;
    return true;
}

// C. 模型回退：由 recoil_hook 自己维持，这里只把来源标出来。
void UseModel()
{
    g_angles = Angles{};
    g_source = Source::Model;
}

} // namespace

const char* SourceName(Source source)
{
    switch (source)
    {
    case Source::Telemetry: return "telemetry";
    case Source::Engine: return "engine";
    case Source::Model: return "model";
    default: return "none";
    }
}

bool Start(const Settings& settings)
{
    g_settings = settings;
    g_active = settings.enabled;
    g_angles = Angles{};
    g_source = settings.enabled ? Source::Model : Source::None;
    g_lastLogged = Source::None;
    if (g_active)
    {
        Log("[punch] aimpunch 跟随启用：telemetry=%d tracking=%.2f decay=%.1f offset=0x%X",
            settings.useTelemetry ? 1 : 0, settings.tracking, settings.decay,
            settings.pawnPunchOffset);
    }
    return g_active;
}

void Stop()
{
    g_active = false;
    g_source = Source::None;
    g_angles = Angles{};
    recoil::FeedEnginePunch(0.0f, 0.0f, false);
}

bool Active() { return g_active; }

void Tick(float dtSeconds, uintptr_t pawn)
{
    if (!g_active)
    {
        return;
    }
    (void)dtSeconds; // 引擎值自带衰减；模型回退的衰减在 recoil_hook 里做

    const float limit = g_settings.maxDeg > 0.0f ? g_settings.maxDeg : 30.0f;
    bool live = TryTelemetry(limit);
    if (!live)
    {
        live = TryEngine(pawn, limit);
    }
    if (!live)
    {
        UseModel();
    }

    recoil::FeedEnginePunch(g_angles.pitch, g_angles.yaw, live);
    recoil::SetEngineTracking(g_settings.tracking);

    if (g_source != g_lastLogged)
    {
        Log("[punch] 来源切换 -> %s (pitch=%.2f yaw=%.2f)", SourceName(g_source),
            g_angles.pitch, g_angles.yaw);
        g_lastLogged = g_source;
    }
}

Angles Current() { return g_angles; }
Source CurrentSource() { return g_source; }
bool Live() { return g_active && g_source != Source::Model && g_source != Source::None; }

} // namespace feel::punch
