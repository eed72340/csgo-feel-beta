#pragma once

#include <cstdint>

#include "anim.h"
#include "weapon_catalog.h"

namespace feel
{
enum class SwitchEvent
{
    None = 0,
    LocalStarted,
    ServerConfirmed,
    ServerPickup,
    Cancelled
};

// 切枪状态机。
//
// 输入：本地窗口消息序号、服务端 switchSeq、诊断遥测、换弹标志。
// 输出：逐类 profile 驱动的首尾归零曲线；攻击冷却不是 draw 动画时钟。
//   · 逐武器 profile 由 WeaponCatalog 提供；
//   · 状态机对外只暴露 Sample() 和事件，不再让调用方自己维护 localAt / serverSeen。
struct SwitchStateMachine
{
    SwitchGate gate;
    DeployAnim anim;
    SwitchProfile profile{};

    bool seeded = false;
    uint32_t serverSeq = 0;
    float localAt = -1e9f;
    uint32_t serverSeqAtLocal = 0;
    SwitchEvent event = SwitchEvent::None;
    // 最近一次「本地按下 → 服务端回执」的时差（秒），只用于日志。
    float confirmedLatency = -1.0f;

    void Reset();

    // 本地按下沿。首次调用只对齐基准，不播动画。返回 true 表示已经起播。
    bool OnLocal(float now, uint32_t localSeq, const SwitchProfile& p, uint32_t currentServerSeq);

    // 服务端快照。返回 true 表示这次是「本地没按过」的补播。
    bool OnSnapshot(float now, uint32_t seq, const SwitchProfile& p,
                    float attackCooldownRemaining, bool hasAttackTiming, bool reloading);

    bool Playing(float now) const;
    float Sample(float now) const;

    // 取走最近一次事件（用于日志），取走后清空。
    SwitchEvent TakeEvent();
};
} // namespace feel
