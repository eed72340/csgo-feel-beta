#include "view_bob.h"

#include <cmath>

#include "log.h"
#include "math3d.h"

namespace feel::vbob
{
namespace
{
Settings g_settings{};
bool g_active = false;
Sample g_sample{};

float Clamp01(float v) { return math::Clamp(v, 0.0f, 1.0f); }

// cl_bobup 偏置：正半周乘 0.5/u，负半周乘 0.5/(1-u)。
// u=0.5 时两边都是 1（对称）；u<0.5 时向上的时间更短、幅度更大。
float BiasWave(float wave, float up)
{
    const float u = math::Clamp(up, 0.05f, 0.95f);
    return wave > 0.0f ? wave * (0.5f / u) : wave * (0.5f / (1.0f - u));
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
    Log("[vbob] 相机 bob 采样启用：cl_bob=%.4f cycle=%.2f up=%.2f speedCap=%.0f",
        settings.params.cl_bob, settings.params.cl_bobcycle, settings.params.cl_bobup,
        settings.params.speedCap);
    return true;
}

void Stop()
{
    g_active = false;
    Reset();
}

bool Active() { return g_active; }

void Reset()
{
    g_sample = Sample{};
}

Sample Tick(float dtSeconds, float speed, float strafe)
{
    if (!g_active)
    {
        return g_sample;
    }
    if (dtSeconds <= 0.0f)
    {
        return g_sample;
    }
    dtSeconds = math::Clamp(dtSeconds, 0.0f, 0.05f);

    const Params& p = g_settings.params;
    const float cap = p.speedCap > 1.0f ? p.speedCap : 250.0f;
    const float ratio = math::Clamp(speed / cap, 0.0f, 1.35f);
    const float cycle = p.cl_bobcycle > 0.05f ? p.cl_bobcycle : 0.98f;

    // 1) 相位推进：满速时每 cycle 秒一个完整周期
    g_sample.rate = ratio / cycle;
    g_sample.phase += dtSeconds * g_sample.rate;
    if (g_sample.phase >= 1.0f)
    {
        g_sample.phase -= std::floor(g_sample.phase);
    }

    // 2) 波形 + cl_bobup 偏置
    const float raw = std::sin(2.0f * math::kPi * g_sample.phase);
    g_sample.wave = BiasWave(raw, p.cl_bobup);

    // 3) 相机偏移：严格线性于速度，静止时 0
    g_sample.cameraUp = p.cl_bob * speed * g_sample.wave;
    g_sample.cameraRight = p.cl_bob * speed * 1.4f * g_sample.wave * math::Clamp(strafe, -1.0f, 1.0f);

    // 4) 视模型采样（与 bob.cpp 同量级，供诊断/后续替换）
    g_sample.viewmodelUp = p.cl_bobamt_vert * ratio * 30.0f * g_sample.wave;
    g_sample.viewmodelRight = p.cl_bobamt_lat * ratio * 22.0f * g_sample.wave * math::Clamp(strafe, -1.0f, 1.0f);
    g_sample.viewmodelLower = p.cl_bob_lower_amt * (1.0f - Clamp01(ratio)) / 45.0f * 34.0f;
    return g_sample;
}

const Sample& Current() { return g_sample; }

} // namespace feel::vbob
