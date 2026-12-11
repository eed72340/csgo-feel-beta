#include "camera_hook.h"

#include <cmath>

#include "log.h"
#include "view_offset.h"

namespace feel::cam
{
namespace
{
Settings g_settings{};
bool g_active = false;
bool g_seeded = false;
bool g_wasGrounded = true;
float g_pitch = 0.0f;      // 位置（度）
float g_velocity = 0.0f;   // 速度（度/秒）
float g_roll = 0.0f;
float g_rollTarget = 0.0f;

float Clamp(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}

void Reset()
{
    g_pitch = 0.0f;
    g_velocity = 0.0f;
    g_roll = 0.0f;
    g_rollTarget = 0.0f;
    g_seeded = false;
    g_wasGrounded = true;
    view::Set(view::Slot::Camera, 0.0f, 0.0f, 0.0f);
}

} // namespace

bool Start(const Settings& settings)
{
    g_settings = settings;
    g_active = settings.enabled;
    Reset();
    if (!g_active)
    {
        return false;
    }
    Log("[cam] 弹簧已启用：k=%.0f landGain=%.2f roll=%.2fdeg max=%.1fdeg",
        settings.stiffness, settings.landGain, settings.strafeRollDeg, settings.maxDeg);
    return true;
}

void Stop()
{
    g_active = false;
    Reset();
}

bool Active() { return g_active; }

void Tick(float dtSeconds, const LocalGameState& state)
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

    if (!g_seeded)
    {
        g_wasGrounded = state.grounded;
        g_seeded = true;
    }

    // 落地：从空中回到地面，且垂直速度够大 -> 给弹簧一个向下的冲量
    if (state.grounded && !g_wasGrounded)
    {
        const float fallSpeed = -state.vz; // vz 向下为负
        if (fallSpeed >= g_settings.landThreshold)
        {
            g_velocity += g_settings.landGain * (fallSpeed / 100.0f);
        }
    }
    // 起跳：轻微上抬
    if (!state.grounded && g_wasGrounded)
    {
        g_velocity -= g_settings.jumpKick;
    }
    g_wasGrounded = state.grounded;

    // 临界阻尼弹簧：a = -k*x - 2*sqrt(k)*v
    const float k = g_settings.stiffness;
    const float damping = 2.0f * std::sqrt(k) * g_settings.recovery;
    const float accel = -k * g_pitch - damping * g_velocity;
    g_velocity += accel * dtSeconds;
    g_pitch += g_velocity * dtSeconds;

    // 横移 roll：一阶低通，跟手但不抖
    g_rollTarget = Clamp(state.strafe, -1.0f, 1.0f) * g_settings.strafeRollDeg;
    const float blend = Clamp(dtSeconds * 12.0f, 0.0f, 1.0f);
    g_roll += (g_rollTarget - g_roll) * blend;

    const float pitch = Clamp(g_pitch, -g_settings.maxDeg, g_settings.maxDeg);
    const float roll = Clamp(g_roll, -g_settings.maxDeg, g_settings.maxDeg);
    view::Set(view::Slot::Camera, pitch, 0.0f, roll);
}

float Pitch() { return g_pitch; }
float Roll() { return g_roll; }

} // namespace feel::cam
