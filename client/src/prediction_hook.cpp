#include "prediction_hook.h"

#include <algorithm>
#include <cmath>

#include "csgo_movement.h"
#include "log.h"
#include "view_offset.h"

namespace feel::pred
{
namespace
{
Settings g_settings{};
bool g_active = false;
move::State g_model{};
float g_divergence = 0.0f;
int g_samples = 0;
uint64_t g_ticks = 0;

float Clamp(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}

move::Params Params() { return move::Params::Csgo(); }

} // namespace

bool Start(const Settings& settings)
{
    g_settings = settings;
    g_active = settings.enabled;
    g_model = move::State{};
    g_divergence = 0.0f;
    g_samples = 0;
    g_ticks = 0;
    if (g_active)
    {
        Log("[pred] 预测层启用：measure=%d airAssist=%d counterAssist=%d tick=%.4fs",
            settings.measure ? 1 : 0, settings.airAssist ? 1 : 0, settings.counterAssist ? 1 : 0,
            settings.tickInterval);
    }
    return g_active;
}

void Stop() { g_active = false; }

bool Active() { return g_active; }

void Observe(float dtSeconds, const LocalGameState& state)
{
    if (!g_active || !g_settings.measure || dtSeconds <= 0.0f)
    {
        return;
    }
    const move::Params params = Params();

    // 模型状态对齐到真实状态（位置不参与，只看速度/落地），
    // 输入用「当前速度方向」近似玩家意图：这样下一步的差就只剩加速模型本身的差。
    g_model.velocity = move::Vec3{state.vx, state.vy, 0.0f};
    g_model.onGround = state.grounded;
    g_model.position = move::Vec3{};

    move::Command command{};
    const float speed = std::sqrt(state.vx * state.vx + state.vy * state.vy);
    command.yawDeg = state.yaw;
    if (speed > 1.0f)
    {
        const float yawOfVelocity = std::atan2(state.vy, state.vx) * 180.0f / 3.14159265358979323846f;
        const float delta = yawOfVelocity - state.yaw;
        // 把「速度方向相对视角的夹角」折回 [-90,90]，再换算成两个输入分量
        float folded = delta;
        while (folded > 180.0f) folded -= 360.0f;
        while (folded < -180.0f) folded += 360.0f;
        const float radians = folded * 3.14159265358979323846f / 180.0f;
        const float forward = std::cos(radians);
        const float side = std::sin(radians);
        command.forward = forward;
        command.side = side;
    }

    move::StepDebug debug{};
    move::StepTick(g_model, command, params, dtSeconds, &debug);

    const float actual = std::sqrt(g_model.velocity.x * g_model.velocity.x +
                                   g_model.velocity.y * g_model.velocity.y);
    const float error = std::fabs(debug.speedAfter - actual);
    g_divergence = g_divergence * 0.98f + error * 0.02f;
    ++g_samples;
    ++g_ticks;
    if (g_ticks % 600 == 0)
    {
        Log("[pred] 模型偏差 EMA=%.2fu/s samples=%d model=%.1f actual=%.1f grounded=%d",
            static_cast<double>(g_divergence), g_samples, static_cast<double>(debug.speedAfter),
            static_cast<double>(actual), state.grounded ? 1 : 0);
    }
}

float Divergence() { return g_divergence; }
int Samples() { return g_samples; }

Assist Solve(const LocalGameState& state, bool moveLeft, bool moveRight, float dtSeconds)
{
    Assist assist{};
    if (!g_active)
    {
        return assist;
    }
    const move::Params params = Params();
    move::State model{};
    model.velocity = move::Vec3{state.vx, state.vy, 0.0f};
    model.onGround = state.grounded;

    if (!state.grounded && g_settings.airAssist)
    {
        int side = 0;
        if (moveLeft && !moveRight) side = -1;
        else if (moveRight && !moveLeft) side = +1;
        else side = move::BestAirStrafeSide(model, state.yaw, params, dtSeconds);
        float gain = 0.0f;
        const move::FixInput input = move::AirStrafeInput(model, state.yaw, side, params, dtSeconds, &gain);
        assist.forward = input.forward;
        assist.side = input.side;
        assist.active = gain > 0.5f;
        return assist;
    }

    if (state.grounded && g_settings.counterAssist && moveLeft && moveRight)
    {
        // A+D 同时按 = 急停：输出反向满幅，比松手快约一帧
        const move::FixInput input = move::CounterStrafeInput(model, state.yaw, params);
        assist.forward = input.forward;
        assist.side = input.side;
        assist.active = true;
        return assist;
    }
    return assist;
}

bool ApplyViewAdditive(float* viewAngles)
{
    if (!g_active || !viewAngles)
    {
        return false;
    }
    const view::Additive additive = view::Sum();
    if (additive.pitch == 0.0f && additive.yaw == 0.0f && additive.roll == 0.0f)
    {
        return false;
    }
    // Source 的 ViewAngles 顺序是 pitch(x), yaw(y), roll(z)
    const float pitch = Clamp(viewAngles[0] + additive.pitch, -89.0f, 89.0f);
    float yaw = viewAngles[1] + additive.yaw;
    while (yaw > 180.0f) yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;
    viewAngles[0] = pitch;
    viewAngles[1] = yaw;
    viewAngles[2] = Clamp(viewAngles[2] + additive.roll, -50.0f, 50.0f);
    return true;
}

float QuantizeTickTime(float timeInto)
{
    const move::SubTickPolicy policy{true, g_settings.tickInterval};
    return move::QuantizeSubTickTime(timeInto, policy);
}

} // namespace feel::pred
