#include "switch_state.h"

#include <algorithm>

namespace feel
{
void SwitchStateMachine::Reset()
{
    gate.Reset();
    anim.Reset();
    profile = SwitchProfile{};
    seeded = false;
    serverSeq = 0;
    localAt = -1e9f;
    serverSeqAtLocal = 0;
    event = SwitchEvent::None;
    confirmedLatency = -1.0f;
}

bool SwitchStateMachine::OnLocal(float now, uint32_t localSeq, const SwitchProfile& p, uint32_t currentServerSeq)
{
    if (!gate.OnLocal(localSeq, now)) return false;

    profile = p;
    localAt = now;
    serverSeqAtLocal = currentServerSeq;
    anim.Start(now, std::max(0.01f, p.amount), std::max(0.12f, p.duration));
    event = SwitchEvent::LocalStarted;
    return true;
}

bool SwitchStateMachine::OnSnapshot(float now, uint32_t seq, const SwitchProfile& p,
                                    float attackCooldownRemaining, bool hasAttackTiming, bool reloading)
{
    (void)attackCooldownRemaining;
    (void)hasAttackTiming;
    (void)reloading; // 换弹中仍允许播 draw；是否起播由服务端 seq 决定。

    if (!seeded)
    {
        seeded = true;
        serverSeq = seq;
        gate.OnServer(seq, now);
        return false;
    }

    bool pickup = false;
    if (seq != serverSeq)
    {
        serverSeq = seq;
        pickup = gate.OnServer(seq, now);

        if (pickup)
        {
            profile = p;
            anim.Start(now, std::max(0.01f, p.amount), std::max(0.10f, p.duration));
            localAt = -1e9f;
            event = SwitchEvent::ServerPickup;
        }
        else if (localAt > -1e8f)
        {
            // 服务端回执只确认本地预测，不用攻击冷却重定时视觉曲线。
            confirmedLatency = now - localAt;
            event = SwitchEvent::ServerConfirmed;
            localAt = -1e9f;
        }
    }

    // 误触撤销：本地按了但 200ms 内服务端没有对应换枪。
    if (localAt > -1e8f && now - localAt > kUnconfirmedCancel && serverSeq == serverSeqAtLocal)
    {
        if (anim.Playing(now)) anim.Abort(now);
        event = SwitchEvent::Cancelled;
        localAt = now; // 让稍后到达的回执继续被吞掉，避免误按先播一次、回执再补一次。
    }

    if (!anim.Playing(now)) anim.Reset();
    return pickup;
}

bool SwitchStateMachine::Playing(float now) const
{
    return anim.Playing(now);
}

float SwitchStateMachine::Sample(float now) const
{
    return anim.Sample(now);
}

SwitchEvent SwitchStateMachine::TakeEvent()
{
    SwitchEvent value = event;
    event = SwitchEvent::None;
    return value;
}
} // namespace feel
