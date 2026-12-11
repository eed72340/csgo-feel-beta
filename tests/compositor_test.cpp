#include "../client/src/compositor.h"
#include <cmath>
#include <cstdio>

static bool Near(float a, float b) { return std::fabs(a - b) < 1e-5f; }

int main()
{
    feel::CompositeInputs in;
    in.baseX = 0.0f;
    in.baseZ = 0.0f;
    in.bobLat = 1.0f;
    in.bobShift = 1.0f;
    in.bobVert = 1.0f;
    in.bobLower = 1.0f;
    in.deployOffset = -0.5f;
    in.recoilOffset = 0.3f;
    in.xScale = 0.02f;
    in.yScale = 0.02f;

    auto out = feel::Compose(in);
    if (!Near(out.x, 0.04f)) return 1;
    // 所有纵向分量统一乘 yScale：(1 - 1 - 0.5 + 0.3) * 0.02 = -0.004
    if (!Near(out.z, -0.004f)) return 2;

    // 上下抵消：bobVert == bobLower 时不产生纵向偏移。
    in.bobVert = 2.0f;
    in.bobLower = 2.0f;
    in.deployOffset = 0.0f;
    in.recoilOffset = 0.0f;
    out = feel::Compose(in);
    if (!Near(out.z, 0.0f)) return 3;

    // 夹紧：x 上限 2.5，z 上限 ±2.0。
    in.bobLat = 1000.0f;
    in.bobShift = 1000.0f;
    in.deployOffset = -10000.0f;
    out = feel::Compose(in);
    if (!Near(out.x, 2.5f)) return 4;
    if (!Near(out.z, -2.0f)) return 5;

    in.deployOffset = 0.0f;
    in.recoilOffset = 10000.0f;
    out = feel::Compose(in);
    if (!Near(out.z, 2.0f)) return 6;

    // 量纲一致性：同样的「设计像素」幅度，切枪与 bob 应当产生同等量级的位移。
    // 这条断言防的是「deploy 忘记乘 yScale」那类回归
    // （0.55 直接被写成 0.55 个 viewmodel 单位，比 bob 大 50 倍、整段撞上限被夹平）。
    feel::CompositeInputs unit;
    unit.yScale = 0.02f;
    unit.deployOffset = -0.55f; // 步枪默认 amount
    const float deployOnly = feel::Compose(unit).z;

    feel::CompositeInputs bobUnit;
    bobUnit.yScale = 0.02f;
    bobUnit.bobLower = 0.55f;
    const float lowerOnly = feel::Compose(bobUnit).z;

    if (!Near(deployOnly, lowerOnly)) return 7;
    if (!Near(deployOnly, -0.011f)) return 8;
    // 而且必须远小于夹紧上限，否则曲线整段会被夹平、看不出渐变。
    if (std::fabs(deployOnly) > 0.5f) return 9;

    std::puts("PASS: compositor x/z formula, cancel, clamp bounds, deploy/bob unit parity");
    return 0;
}