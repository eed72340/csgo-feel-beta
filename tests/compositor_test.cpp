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
    if (!Near(out.z, -0.2f)) return 2;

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
    in.deployOffset = -10.0f;
    out = feel::Compose(in);
    if (!Near(out.x, 2.5f)) return 4;
    if (!Near(out.z, -2.0f)) return 5;

    in.deployOffset = 0.0f;
    in.recoilOffset = 10.0f;
    out = feel::Compose(in);
    if (!Near(out.z, 2.0f)) return 6;

    std::puts("PASS: compositor x/z formula, cancel, clamp bounds");
    return 0;
}
