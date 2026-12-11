#include "compositor.h"

#include <algorithm>

namespace feel
{
CompositeOffsets Compose(const CompositeInputs& in)
{
    CompositeOffsets out;
    out.x = std::clamp(in.baseX + (in.bobLat + in.bobShift) * in.xScale, -2.0f, 2.5f);
    out.z = std::clamp(in.baseZ + (in.bobVert - in.bobLower) * in.yScale
                       + in.deployOffset + in.recoilOffset, -2.0f, 2.0f);
    return out;
}
} // namespace feel
