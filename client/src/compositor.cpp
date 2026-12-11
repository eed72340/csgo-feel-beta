#include "compositor.h"

#include <algorithm>

namespace feel
{
CompositeOffsets Compose(const CompositeInputs& in)
{
    CompositeOffsets out;
    out.x = std::clamp(in.baseX + (in.bobLat + in.bobShift) * in.xScale, -2.0f, 2.5f);
    // 切枪下沉与后坐上扬的 amount 和 bob 一样是「设计像素」，必须同样乘 yScale。
    // 之前 deploy/recoil 没乘，等价于把 0.55 直接写成 0.55 个 viewmodel 单位
    // （比 bob 大 50 倍），曲线整段撞到上限被夹平，看起来就是「没有渐变」。
    out.z = std::clamp(in.baseZ + (in.bobVert - in.bobLower + in.deployOffset + in.recoilOffset)
                           * in.yScale,
                       -2.0f, 2.0f);
    return out;
}
} // namespace feel
