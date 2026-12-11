#include "fire_gate.h"

namespace feel
{
void FireGate::Reset()
{
    serverSeq = 0;
    seeded = false;
    pending = 0;
    predictedAt = -1e9f;
}

bool FireGate::OnLocal(float now, bool allowed)
{
    if (!allowed) return false;
    ++pending;
    predictedAt = now;
    return true;
}

int FireGate::OnServer(uint32_t seq)
{
    if (!seeded)
    {
        seeded = true;
        serverSeq = seq;
        return 0;
    }

    uint32_t delta = seq - serverSeq;
    if (delta == 0) return 0;

    // 插件热重载会从 0 重新计数，换图也可能出现大跳变。把「显然不是本轮连发」
    // 的差值当作重新对齐：丢掉本地待确认的预测，不补发一大串冲量。
    if (delta > 16u)
    {
        serverSeq = seq;
        pending = 0;
        predictedAt = -1e9f;
        return 0;
    }

    serverSeq = seq;

    int confirmed = delta > static_cast<uint32_t>(pending) ? pending : static_cast<int>(delta);
    pending -= confirmed;
    if (pending == 0) predictedAt = -1e9f;

    return static_cast<int>(delta) - confirmed;
}

bool FireGate::ShouldCancel(float now) const
{
    return pending > 0 && now - predictedAt > kFireUnconfirmed;
}

void FireGate::Cancel()
{
    pending = 0;
    predictedAt = -1e9f;
}
} // namespace feel
