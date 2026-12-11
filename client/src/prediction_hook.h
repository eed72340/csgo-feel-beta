#pragma once

// prediction_hook.h —— 玩家移动预测。
//
// 两层，作用完全不同，不要混：
//   1. 预测（本地渲染/手感）：客户端自己跑一遍 csgo_movement::StepTick，用来
//      (a) 和引擎真实状态逐步比对，量化「我们还差多少」（measure）
//      (b) 在本地把相机 bob / 弹簧接到模型速度上（让视觉跟手）
//      改预测**不会**改服务器上的移动：服务器会用同样的输入自己再算一遍。
//   2. 输入（服务器真正认的）：usercmd 里的 forwardmove/sidemove/buttons。
//      想真的改移动，只能改这里 —— counter-strafe 辅助、空中拉速辅助都在这层。
//      ApplyViewAdditive 也在这层（把 camera/recoil 的偏移加进 viewangles）。
//
// 为什么默认不动 usercmd：
//   CS2 的 CUserCmd 布局没有随客户端发布，字段偏移必须现场确认；本模块把
//   「怎么改」写清楚了（Solve/ApplyViewAdditive 是纯函数，可离线断言），
//   但把「改哪里」留给调用方显式传入指针，避免在没确认布局时写坏内存。

#include "game_state.h"

namespace feel::pred
{
struct Settings
{
    bool enabled = false;
    bool measure = true;      // 模型 vs 真实，逐步记偏差
    bool airAssist = false;   // 空中拉速辅助（生成 usercmd 值，不自己写）
    bool counterAssist = false;
    float tickInterval = 0.015625f; // 64 tick
};

bool Start(const Settings& settings);
void Stop();
bool Active();

// 工作线程 tick：用真实状态驱动一份并行模型，统计速度偏差（EMA，u/s）。
void Observe(float dtSeconds, const LocalGameState& state);

// 最近一次偏差（u/s）与样本数；用于 !feel / 日志「我们到底像不像 CS:GO」。
float Divergence();
int Samples();

struct Assist
{
    float forward = 0.0f; // 目标 forwardmove（-450..450）
    float side = 0.0f;
    bool active = false;
};

// 生成辅助输入。moveLeft/moveRight 是玩家当前按的 A/D，用于选拉速方向。
Assist Solve(const LocalGameState& state, bool moveLeft, bool moveRight, float dtSeconds);

// 把 view_offset 的附加量加进一份 viewangles（pitch,yaw,roll，度）。
// 返回 true 表示确实改动了（全部为 0 时不动，避免无意义写）。
bool ApplyViewAdditive(float* viewAngles);

// 模型侧的 tick 策略（CS:GO 是「一个 tick 一条命令」，CS2 是亚 tick 插值）。
float QuantizeTickTime(float timeInto);

} // namespace feel::pred
