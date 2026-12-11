#pragma once

// aimpunch.h —— 跟随引擎真实 aimpunch。
//
// CS:GO/CS2 的后坐分两段：
//   1. 服务器/引擎算弹道，把 aimpunch（pitch,yaw）加到视角上，并在 view_recoil_tracking
//      里给出跟踪系数（默认 0.45，武器在不同状态下会改）；
//   2. 客户端把「已经加上去的 punch」再反着补回去 —— 这就是 RCS。
// 想做得像，第一步必须读**引擎真实值**，不能自己按射速编。三条来源按可靠性排序：
//
//   A. Telemetry（首选，真实引擎值）
//      服务端插件用 schema 读 CCSPlayer_AimPunchServices::m_predictableBaseAngle，
//      写进共享内存的 punchPitch/punchYaw + kPunchLive（见 telemetry.h v2 段）。
//      这条路拿到的是引擎当前帧的 punch，含武器差异与衰减，不需要任何 RVA。
//   B. Engine（客户端直读，需偏移）
//      pawn + pawnPunchOffset 处的两个 float（m_predictableBaseAngle.x/y）。
//      偏移没有公开，必须由使用者确认后写进 ini；读到的值要过「有限 + |v|<=maxDeg」校验，
//      不过就当作不可用（绝不拿野指针去写视角）。
//   C. Model（回退）
//      没有 A 也没有 B 时，回到 recoil_hook 自己的每发累积模型。
//
// 无论走哪条，最终都由 recoil_hook 统一发布到 view::Slot::Recoil，
// 避免两个模块同时写同一个槽导致叠加两次。

#include <cstdint>

namespace feel::punch
{
enum class Source
{
    None = 0,
    Telemetry, // 服务端读的引擎值
    Engine,    // 客户端直读 pawn
    Model,     // 本地模型回退
};

const char* SourceName(Source source);

struct Settings
{
    bool enabled = false;
    bool useTelemetry = true;          // 允许走共享内存
    float tracking = 1.0f;             // view_recoil_tracking 的等价系数（0..1.5）
    float decay = 9.0f;                // 模型回退时的指数回升
    float maxDeg = 30.0f;              // 读数合理性上限，超出直接判为不可用
    uint32_t pawnPunchOffset = 0;      // 未确认为 0：不读客户端内存
};

struct Angles
{
    float pitch = 0.0f; // Source 约定：负 = 视角被顶上去
    float yaw = 0.0f;
};

bool Start(const Settings& settings);
void Stop();
bool Active();

// 每 tick 调一次。pawn 可为 0（表示只走 A/C 两条路）。
void Tick(float dtSeconds, uintptr_t pawn);

Angles Current();
Source CurrentSource();
bool Live(); // true = 拿到引擎/遥测真实值
} // namespace feel::punch
