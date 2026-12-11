#include "bob.h"

#include <algorithm>
#include <cmath>

namespace feel
{
namespace
{
constexpr float kTau = 6.2831853f;
constexpr float kDesignWidth = 1600.0f;

float Clamp(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}
}

void BobReset(BobState& state)
{
    state = BobState{};
}

void BobFire(BobState& state, float kickDegrees)
{
    state.velocity += kickDegrees * 70.0f; // 与 GUI 的 Sim.Fire 相同
    state.flash = 1.0f;
}

float BobDecayPunch(float punch, float punchDecay, float dt)
{
    return punch * std::exp(-std::max(1.0f, punchDecay) * 0.95f * dt);
}

void BobUpdate(BobState& state, const BobSettings& s, float dt,
               float speed, float strafe)
{
    if (!std::isfinite(dt) || !std::isfinite(speed) || !std::isfinite(strafe) || dt <= 0.0f) return;
    dt = std::min(dt, 0.05f);

    speed = std::max(0.0f, speed);
    state.speed = speed;
    float ratio = Clamp(speed / 250.0f, 0.0f, 1.35f);
    float bob = s.bob > 0.5f ? 1.0f : 0.0f;

    // No idle clock: phase advances with travelled distance, not key states.
    float cyclesPerSecond = ratio / std::max(0.12f, s.bobCycle);
    state.phase += dt * kTau * cyclesPerSecond;
    if (state.phase > kTau * 1000.0f) state.phase -= kTau * 1000.0f;

    // cl_bobup：0.5 对称；<0.5 偏向下，>0.5 偏向上。旧服务端没有该字段时保持 0.5。
    float up = Clamp(s.bobUp, 0.0f, 1.0f);
    auto applyUp = [up](float v) {
        return v > 0.0f ? v * (up * 2.0f) : v * ((1.0f - up) * 2.0f);
    };

    // 静止（speed == 0）或整个晃动关闭时，四个输出恒为 0：
    // ratio 为 0 → 所有含 ratio 的项为 0；bob 为 0 → 所有含 bob 的项为 0；
    // shift 项还额外乘了 Clamp(speed/120) 与 bob，同样为 0。
    // 这时省掉 3 次 sin / 1 次 sin，比算出来再乘 0 便宜得多。
    if (ratio > 0.0f && bob > 0.0f)
    {
        float lat = std::sin(state.phase) * s.amtLat * ratio * 44.0f * bob;
        float vert = applyUp(std::sin(state.phase * 2.0f + 1.5707963f) * s.amtVert * ratio * 30.0f * bob);
        float lower = s.lowerAmt / 45.0f * ratio * ratio * 34.0f * bob;

        if (s.newBob > 0.5f)
        {
            vert = applyUp(std::sin(state.phase * 2.0f) * s.amtVert * ratio * 20.0f * bob);
            lower *= 0.5f;
        }

        float shiftAmt = strafe >= 0.0f ? s.shiftRight : s.shiftLeft;
        state.lat = lat;
        state.vert = vert;
        state.lower = lower;
        state.shift = -strafe * shiftAmt * 9.0f * Clamp(speed / 120.0f, 0.0f, 1.0f) * bob;
    }
    else
    {
        state.lat = 0.0f;
        state.vert = 0.0f;
        state.lower = 0.0f;
        state.shift = 0.0f;
    }

    // 枪模上扬弹簧。
    // stiffness 是编译期常量，sqrt(stiffness) 也是常量：预先算好，
    // 避免每帧一次 sqrt（500Hz 下就是每秒 500 次）。
    constexpr float stiffness = 320.0f;
    constexpr float dampingUnit = 2.0f * 17.88854381999832f; // 2 * sqrt(320)
    float zeta = Clamp(s.punchDecay / 18.0f, 0.3f, 3.0f);
    float damping = dampingUnit * zeta;
    state.velocity += (-stiffness * state.vmPitch - damping * state.velocity) * dt;
    state.vmPitch += state.velocity * dt;

    state.punch = BobDecayPunch(state.punch, s.punchDecay, dt);
    state.flash = std::max(0.0f, state.flash - dt * 11.0f);

    (void)kDesignWidth;
}
}
