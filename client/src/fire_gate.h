#pragma once

#include <cstdint>

namespace feel
{
// 开火预测的服务端回执窗口。
//
// 真实开火的 EventWeaponFire 要等 usercmd 上行 + 事件派发 + 下一 tick 快照，
// 客户端通常晚 1 tick 才看到 fireSeq 变化。第一发上扬改为本地按下沿立刻起播，
// 服务端 fireSeq 只用来确认；确认不了（空仓 / 换弹 / 聊天框误触）就撤销。
//
// 150ms 覆盖 64 tick（15.6ms）× 若干 tick + 网络抖动；曲线此时已过峰值，
// 撤销几乎是看不见的。
constexpr float kFireUnconfirmed = 0.15f;

struct FireGate
{
    uint32_t serverSeq = 0;
    bool seeded = false;
    int pending = 0;             // 本地已起播、还没等到服务端回执的发数
    float predictedAt = -1e9f;   // 最近一次本地预测的时刻

    void Reset();

    // 本地按下沿。allowed=false 时（刀 / 投掷物 / 换弹 / 冷却中）不预测。
    bool OnLocal(float now, bool allowed);

    // 服务端真实开火序号。首次调用只对齐基准；返回「服务端比本地多出来的发数」，
    // 让调用方补发冲量（例如连发时本地漏采了一次按下）。
    int OnServer(uint32_t seq);

    // 本地预测迟迟没有回执 → 应当撤销。
    bool ShouldCancel(float now) const;

    void Cancel();

    int Pending() const { return pending; }
};
} // namespace feel
