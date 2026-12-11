#pragma once

// engine_bob.h —— 直接采样「引擎自己算出来的 bob」，不再自己算相位（namespace feel::ebob）。
//
// 上一版的缺陷：vbob 用自算相位仿 cl_bob* 的公式。参数是 CS:GO 的默认值，但
//   1. 引擎的 bob 还受 m_flMaxSpeed、ducking、landing 惩罚等影响，公式没覆盖；
//   2. 服务器改 ConVar（cl_bobcycle 被玩家/插件调过）我们算出来就是错的；
//   3. calc 出来的相位与引擎相位永远不同步（引擎按 m_flBobTime 累积）。
//
// 这一版的思路：**不找 CalcViewBob，也能采样它的输出。**
//   - CalcViewBob 在 client.dll 里没有符号（CS:GO 泄漏源码只有声明、没有定义），
//     但它一定读过 cl_bob / cl_bobcycle / cl_bobup / cl_bobamt_lat / cl_bobamt_vert /
//     cl_bob_lower_amt 这六个 ConVar；
//   - 这六个 ConVar 的地址在运行时是已知的（BindFloatCvar 同时给出 ConVar* 与 ConVarRef*）；
//   - 于是在 .text 里找「RIP 相对引用同时命中多个 ConVar」的函数（hook::FindRipRefsToAny），
//     再用 hook::FindCallersOf 拿到调用点，挂 CallHook；
//   - detour 里把「指向 3 个 float 的那个参数」抓下来 —— 那就是引擎每帧写出的 eyeOrigin
//     增量（世界单位，垂直方向可直接喂给 eye::Tick）。
//
// 行为校验（不靠猜）：去掉直流后，站着不动时振幅必须 < stillAmplitude，
// 移动时振幅必须 > moveAmplitude。两条同时满足才 accepted，否则换下一个候选。
//
// fail-closed：锚点不够 / 没有候选 / 校验不通过 → 一个字节都不写，Sample.valid 永远是 false。

#include <windows.h>
#include <cstdint>

#include "mem.h"

namespace feel::ebob
{
struct Anchor
{
    uintptr_t target = 0;   // ConVar* 或 ConVarRef* 的地址
    const char* name = "";  // "cl_bob" ...
};

struct Settings
{
    bool enabled = false;
    int maxCandidates = 3;        // 依次试几个候选函数
    int minSamples = 32;          // 每组至少多少个样本才判定
    float stillAmplitude = 0.02f; // 静止时允许的峰峰值（世界单位）
    float moveAmplitude = 0.12f;  // 移动时必须超过的峰峰值
    float stillSpeed = 10.0f;     // <= 这个速度算静止
    float moveSpeed = 120.0f;     // >= 这个速度算移动
    float freshnessSeconds = 0.25f;
    bool log = true;
};

struct Sample
{
    bool valid = false;
    float up = 0.0f;    // 垂直分量（DC 已去除，世界单位）
    float fwd = 0.0f;   // 水平分量按 yaw 投影
    float side = 0.0f;
    float rawUp = 0.0f;
    float stillAmp = 0.0f;
    float moveAmp = 0.0f;
    long calls = 0;
    const char* state = "idle"; // idle / probing / measuring / accepted / rejected
};

struct Status
{
    int anchors = 0;
    int refs = 0;
    int candidates = 0;
    bool hooked = false;
    uintptr_t function = 0;
    uintptr_t callSite = 0;
    int captureArg = -1;
    long calls = 0;
    char message[224] = {};
};

// anchors 一般传 6 个 cl_bob* 的 ConVar* 与 ConVarRef*（重复去重由 Start 做）。
bool Start(const ModuleInfo& client, const Anchor* anchors, int anchorCount, const Settings& settings);
void Stop();

// 每 tick 调一次：推进校验状态机并返回当前采样值。
Sample Poll(float yawDegrees, float speed);

Status Get();
const char* Describe(const Status& status);

// ---------------- 纯函数（离线可测） ----------------

// 3 个 float 是否像一段世界坐标/向量：有限、绝对值 < 20000、不同时为 0。
bool PlausibleVector(const float* values);

// 按 yaw（角度制）把水平位移投影到前/右。
void ProjectHorizontal(float dx, float dy, float yawDegrees, float& forward, float& side);

// 按速度分成「静止组 / 移动组」，各算峰峰值。
void SplitAmplitude(const float* values, const float* speeds, int count, float stillSpeed, float moveSpeed,
                    float& stillAmplitude, float& moveAmplitude);
} // namespace feel::ebob
