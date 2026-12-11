#pragma once

// camera_hook.h —— 相机弹簧。
//
// CS:GO 的镜头不是一个「死」在眼位的相机：落地、起跳、急停都会带一次欠阻尼的过冲，
// 横向移动时还有一点 roll。CS2 把这类效果收得很干净，观感就是「轻但没味道」。
// 这里用临界阻尼弹簧重建：加速度 a = -k*x - c*v（c = 2*sqrt(k)），
// 参数全在 ini 里可调，且输出夹在 maxDeg 以内，不会把视角甩出去。
//
// 应用层：结果写进 view_offset 的 Camera 槽；真正加到视角上由 usercmd / eye-angle
// 写入路径完成（见 prediction_hook.cpp 的 ApplyViewAdditive）。
// 所以这个模块单独启用时只保证「算对了」，观感取决于应用层是否接上。

#include "game_state.h"

namespace feel::cam
{
struct Settings
{
    bool enabled = false;
    float stiffness = 170.0f;    // 弹簧刚度（1/s²）
    float landGain = 0.55f;      // 落地冲击增益（度 / 100u/s 垂直速度）
    float landThreshold = 150.0f;// 触发冲击的最小落地速度（u/s）
    float jumpKick = 1.4f;       // 起跳的轻微上抬（度）
    float strafeRollDeg = 1.2f;  // 横移满速时的 roll（度）
    float maxDeg = 9.0f;         // 输出上限
    float recovery = 1.0f;       // 阻尼倍率（<1 更晃，>1 更快收）
};

bool Start(const Settings& settings);
void Stop();
bool Active();

// 每个工作线程 tick 调用：内部做落地/起跳边沿检测、弹簧积分、发布到 view::Slot::Camera。
void Tick(float dtSeconds, const LocalGameState& state);

// 当前输出（度）：pitch 正 = 向下（Source 约定），roll 正 = 向右倾。
float Pitch();
float Roll();
} // namespace feel::cam
