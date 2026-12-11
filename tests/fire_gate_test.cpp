#include "../client/src/fire_gate.h"
#include <cstdio>

int main()
{
    feel::FireGate gate;

    // 首次服务端序号只对齐基准，不补发。
    if (gate.OnServer(10) != 0) return 1;
    if (gate.Pending() != 0) return 2;

    // 本地按下 → 起播；服务端 +1 → 确认，不重复补发。
    if (!gate.OnLocal(1.0f, true)) return 3;
    if (gate.Pending() != 1) return 4;
    if (gate.OnServer(11) != 0) return 5;
    if (gate.Pending() != 0) return 6;

    // 一次快照里合并了两次按下：第二次没被回执覆盖，进入待撤销。
    if (!gate.OnLocal(2.0f, true)) return 7;
    if (!gate.OnLocal(2.01f, true)) return 8;
    if (gate.OnServer(12) != 0) return 9;
    if (gate.Pending() != 1) return 10;
    if (gate.ShouldCancel(2.10f)) return 11;             // 还没到 150ms
    if (!gate.ShouldCancel(2.01f + feel::kFireUnconfirmed + 0.01f)) return 12;
    gate.Cancel();
    if (gate.Pending() != 0) return 13;

    // 服务端比本地多出来的发数要返回给调用方补冲量。
    if (gate.OnServer(15) != 3) return 14;

    // allowed=false（刀 / 投掷物 / 换弹 / 冷却中）不预测。
    if (gate.OnLocal(3.0f, false)) return 15;
    if (gate.Pending() != 0) return 16;

    // 序号回退（热重载归零）按无符号差值处理，不应产生负补发。
    if (gate.OnServer(1) != 0) return 17;
    if (gate.OnServer(3) != 2) return 18;

    gate.Reset();
    if (gate.Pending() != 0 || gate.serverSeq != 0 || gate.seeded) return 19;

    std::puts("PASS: fire gate seed/local-predict/confirm/cancel/extra-shots/disabled/wrap");
    return 0;
}
