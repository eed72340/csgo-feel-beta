#pragma once

// view_bob.h —— 相机 bob，按引擎的 cl_bob 系列 cvar 采样。
//
// 与 bob.cpp 的区别（两个完全不同的东西，别混）：
//   bob.cpp      = 视模型（手里的枪）晃动，走 viewmodel_offset，常数是手调的像素量；
//   view_bob.cpp = 相机（眼睛）晃动，走 eye origin，参数就是 CS:GO 的 cl_bob 家族。
//
// 采样模型（cvar 语义来自游戏默认值，相位映射是从语义重建的，引擎源码未公开）：
//   1. 相位推进：rate = (speed / speedCap) / cl_bobcycle
//      —— 满速时每 cl_bobcycle 秒走完一个完整周期，慢走时按速度比例变慢；
//   2. 波形：sin(2π·phase)，再用 cl_bobup 把正半周拉长：
//      cl_bobup=0.5 对称；cl_bobup<0.5 表示「向上的时间占比更小、幅度更大」；
//   3. 幅度：camera.up = cl_bob · speed · wave —— 线性于速度，静止时严格为 0；
//   4. 横向：跟随 strafe（-1..1），幅度再乘 1.4（侧向视觉权重比纵向略大）。
//
// 默认值取自 CS:GO legacy 的 cl_bob=0.002 / cl_bobcycle=0.98 / cl_bobup=0.5。

namespace feel::vbob
{
struct Params
{
    float cl_bob = 0.002f;
    float cl_bobcycle = 0.98f;
    float cl_bobup = 0.5f;
    float cl_bobamt_lat = 0.33f;
    float cl_bobamt_vert = 0.14f;
    float cl_bob_lower_amt = 21.0f;
    float speedCap = 250.0f;
};

struct Settings
{
    bool enabled = false;
    bool camera = true;     // 输出相机偏移
    bool viewmodel = true;  // 输出视模型采样（供 bob.cpp / 诊断使用）
    Params params{};
};

struct Sample
{
    float phase = 0.0f;       // 0..1，一个完整周期
    float rate = 0.0f;        // 周期/秒
    float wave = 0.0f;        // -1..1，已按 cl_bobup 偏置
    float cameraUp = 0.0f;    // 世界单位，正 = 向上
    float cameraRight = 0.0f; // 世界单位，正 = 向右
    float viewmodelUp = 0.0f;
    float viewmodelRight = 0.0f;
    float viewmodelLower = 0.0f; // 静止时的下移量（度）
};

bool Start(const Settings& settings);
void Stop();
bool Active();

// 每 tick 调用；speed 是水平速度（u/s），strafe 是 -1..1 的横向占比。
Sample Tick(float dtSeconds, float speed, float strafe);

const Sample& Current();
void Reset();
} // namespace feel::vbob
