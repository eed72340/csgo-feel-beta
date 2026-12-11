#pragma once

// recoil_hook.h —— 后坐角应用。
//
// CS:GO 的后坐是「服务器算弹道 → 下发 aimpunch → 客户端把 punch 加到视角」，
// 客户端能改的只有最后一步：punch 的呈现，以及「把 punch 反着加回视角」的补偿量。
// 两条路：
//   A. 视觉：punch 累积 + 指数回升（本模块的模型），走 view_offset 的 Recoil 槽；
//   B. 补偿（服务器认的那条）：把 -punch*compensation 加进 usercmd 的 viewangles，
//      准星因此停在目标上——这就是所有 RCS 的原理。
// 两者可叠加：compensation=0 只做视觉；compensation=1 是完整 RCS。

#include <cstdint>

#include "weapon_catalog.h"

namespace feel::recoil
{
struct Settings
{
    bool enabled = false;
    float compensation = 1.0f;   // 0..1.5，写进 usercmd 的比例
    float punchDecay = 9.0f;     // 指数回升速度（越大越快回正）
    float perShotPitch = 1.55f;  // 单发竖直 punch（度）
    float perShotYaw = 0.32f;    // 单发水平 punch（度），逐发左右交替
    float maxDeg = 12.0f;        // 累积上限
};

bool Start(const Settings& settings);
void Stop();
bool Active();

// 由 bob_apply 的开火边沿调用：弹匣下降那一刻弹匣数变化 1..3。
void OnShot(WeaponClass cls);

// 工作线程 tick：衰减 + 发布到 view::Slot::Recoil。
void Tick(float dtSeconds);

// 引擎真实 punch（由 aimpunch 每 tick 喂进来）。live=true 时用引擎值发布，
// 本地累积模型退居为回退路径，两者不会叠加。
void FeedEnginePunch(float pitch, float yaw, bool live);
void SetEngineTracking(float tracking);
bool EngineLive();

struct Punch
{
    float pitch = 0.0f; // Source 约定：负 = 视角被顶上去
    float yaw = 0.0f;
    int shots = 0;
};

const Punch& Current();
float Pitch();
float Yaw();
} // namespace feel::recoil
