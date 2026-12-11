#include "../client/src/switch_state.h"
#include <cmath>
#include <cstdio>

int main()
{
    feel::SwitchProfile p;
    p.amount = 0.50f;
    p.duration = 0.35f;

    // 服务端基准只对齐，不播。
    feel::SwitchStateMachine m;
    if (m.OnSnapshot(0.0f, 10, p, 0.0f, false, false)) return 1;

    // 第一次本地序号只对齐，第二次才起播。
    if (m.OnLocal(0.05f, 1, p, 10)) return 2;
    if (!m.OnLocal(0.10f, 2, p, 10)) return 3;
    if (!m.Playing(0.12f)) return 4;
    if (m.Sample(0.10f) != 0.0f) return 5; // 曲线首帧严格为 0

    // 服务端回执：吞掉，不重复播，并记录确认时差。
    if (m.OnSnapshot(0.20f, 11, p, 0.0f, false, false)) return 6;
    if (m.TakeEvent() != feel::SwitchEvent::ServerConfirmed) return 7;
    if (m.confirmedLatency < 0.05f) return 8;

    // 本地没按过：服务端换枪要补播。
    feel::SwitchStateMachine n;
    n.OnSnapshot(0.0f, 10, p, 0.0f, false, false);
    if (!n.OnSnapshot(0.10f, 11, p, 0.0f, false, false)) return 9;
    if (n.TakeEvent() != feel::SwitchEvent::ServerPickup) return 10;
    if (!n.Playing(0.12f)) return 11;

    // 攻击冷却仅供诊断，确认回执与补播都遵循逐类 profile 时长。
    feel::SwitchStateMachine r;
    r.OnSnapshot(0.0f, 10, p, 0.0f, false, false);
    r.OnLocal(0.01f, 1, p, 10);
    r.OnLocal(0.10f, 2, p, 10);
    r.OnSnapshot(0.15f, 11, p, 0.20f, true, false);
    if (std::fabs(r.anim.duration - 0.35f) > 0.001f) return 12;

    feel::SwitchStateMachine ack;
    ack.OnSnapshot(0.0f, 10, p, 0.0f, false, false);
    ack.OnLocal(0.01f, 1, p, 10);
    ack.OnLocal(0.10f, 2, p, 10);
    ack.OnSnapshot(0.15f, 11, p, 0.05f, true, false);
    if (std::fabs(ack.anim.duration - 0.35f) > 0.001f) return 15;
    if (ack.TakeEvent() != feel::SwitchEvent::ServerConfirmed) return 16;

    feel::SwitchStateMachine pickup;
    pickup.OnSnapshot(0.0f, 10, p, 0.0f, false, false);
    if (!pickup.OnSnapshot(0.10f, 11, p, 0.05f, true, false)) return 17;
    if (std::fabs(pickup.anim.duration - 0.35f) > 0.001f) return 18;

    // 本地按了但服务端 200ms 内没换枪：撤销。
    feel::SwitchStateMachine c;
    c.OnSnapshot(0.0f, 10, p, 0.0f, false, false);
    c.OnLocal(0.01f, 1, p, 10);
    c.OnLocal(0.10f, 2, p, 10);
    c.OnSnapshot(0.35f, 10, p, 0.0f, false, false);
    if (c.TakeEvent() != feel::SwitchEvent::Cancelled) return 13;

    c.Reset();
    if (c.Playing(0.4f) || c.TakeEvent() != feel::SwitchEvent::None) return 14;

    std::puts("PASS: switch state seed/local/confirm/pickup/retime/cancel/reset");
    return 0;
}
