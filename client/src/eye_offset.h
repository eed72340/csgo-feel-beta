#pragma once

// eye_offset.h —— 相机 bob 的「真实写入口」：直接写 pawn 的视线偏移（m_vecViewOffset）。
//
// 为什么这里才对：
//   视角位置 = pawn 原点 + 视线偏移(eye origin)。CS:GO 的 CalcViewBob 改的就是 eye origin
//   （Source SDK game/client/c_baseplayer.cpp 的调用链里它写 eyeOrigin，不动 eyeAngles）。
//   viewmodel_offset_* 只挪枪模，动不了相机；写视线偏移才是同一层的东西。
// 为什么需要标定而不是写死：
//   这个字段的偏移不公开，且每次更新会挪。但引擎对「蹲下」的处理会把 z 从约 64 改到约 46，
//   x / y 保持 0。于是「站立快照 vs 蹲下快照里，唯一一个 z 变了 6~30、x/y 不变的三元组」
//   就是它。ScanTriples / DiffStandCrouch 是纯函数，可以离线断言；标定值由 ini 记住。
// 写入安全：
//   offset < 0（未标定）时 Tick 一个字节都不写，也不会去猜地址 —— fail-closed。

#include <cstdint>
#include <vector>

namespace feel::eye
{
// pawn 内存里「像视线偏移」的三元组。
struct Triple
{
    int offset = 0; // 相对 pawn 的字节偏移
    float x = 0;
    float y = 0;
    float z = 0;
};

struct Settings
{
    bool enabled = false;
    int offset = -1;        // viewoffset_offset：标定出来的偏移，-1 = 未标定
    float gain = 1.0f;      // 相机 bob 的幅度倍率
    float maxDelta = 6.0f;  // 单帧最多改多少世界单位（防止写飞）
    bool log = true;
};

// 在 [base, base+bytes) 里按 4 字节对齐找「前两个分量接近 0、第三个在 [20,90]」的浮点三元组。
// 读不到内存返回 false（out 清空）。
bool ScanTriples(uintptr_t base, size_t bytes, std::vector<Triple>& out, size_t maxOut = 64);

// 站立 / 蹲下两帧快照做差，返回唯一满足「z 下降 minDrop..maxDrop 且 |dx|,|dy| < 0.5」的偏移。
// 没有候选或有多个候选（歧义）都返回 -1 —— 歧义时宁可不写。
int DiffStandCrouch(const std::vector<Triple>& stand, const std::vector<Triple>& crouch,
                    float minDrop = 6.0f, float maxDrop = 30.0f, float* outDrop = nullptr);

// 引擎自己的 z = 读到的 z - 我们上一帧加进去的量，否则每帧叠加会自激。
inline float UpdateBase(float readZ, float lastApplied) { return readZ - lastApplied; }

bool ReadZ(uintptr_t pawn, int offset, float& z);
bool WriteZ(uintptr_t pawn, int offset, float z);

bool Start(const Settings& settings);
void Stop();
bool Active();
int Offset();

// 每帧调用：delta = 想要加的视角抬升（世界单位，正 = 抬高）。
// 返回实际写入的 z；未启用 / offset<0 / 读不到内存时返回 0 且不写。
float Tick(uintptr_t pawn, float delta);

void Reset();
float LastApplied();

// ---------------------------------------------------------------------------
// 站/蹲自动标定
//
// 为什么需要状态机而不是「站一帧、蹲一帧做差」：
//   蹲/站切换的那几帧 z 在斜坡上（引擎每 tick 按 duck 速度插值），
//   随便取一帧就会得到 3~40 之间的任意差值，于是 DiffStandCrouch 要么找不到
//   要么同时命中多个候选 —— 这就是「采样跨 tick 误判」。
//   这里要求「连续 plateauTicks 帧内抖动 <= tolerance」才算一个平台，
//   且站/蹲两个平台必须来自两段不同的稳定窗口，才允许做差。
//
// 另外：读到的 z 会包含我们自己上一帧写进去的 delta，采样一律用
//   base = readZ - LastApplied，否则标定会把 bob 当成蹲下。
// ---------------------------------------------------------------------------
enum class CalibPhase
{
    Idle,
    WaitStand,
    WaitCrouch,
    Locked,
    Failed,
};

const char* CalibPhaseName(CalibPhase phase);

struct CalibSettings
{
    int plateauTicks = 8;       // 平台所需连续帧数（60fps 下约 0.13s）
    float tolerance = 0.35f;    // 平台内允许的抖动（世界单位）
    float minDrop = 6.0f;       // 站→蹲的合理下降范围
    float maxDrop = 30.0f;
    int timeoutTicks = 1200;    // 单阶段超时（60fps 下 20s）
    int revalidateTicks = 600;  // 锁定后多久复核一次基线
    float driftTolerance = 1.5f;
    float minStandZ = 40.0f;
    float maxStandZ = 90.0f;
    int maxAttempts = 3;        // 歧义/超时重试次数，超过就 Failed
};

struct CalibStatus
{
    CalibPhase phase = CalibPhase::Idle;
    int ticks = 0;         // 当前阶段已过 tick
    int attempts = 0;
    int offset = -1;
    float standZ = 0.0f;
    float crouchZ = 0.0f;
    float drop = 0.0f;
    int stableTicks = 0;   // 当前已稳定的连续帧数
    int candidates = 0;
    const char* reason = "";
};

// 只读采样器：不写任何内存，可离线测试。
class Calibrator
{
public:
    void Begin(const CalibSettings& settings);
    void End();

    // 每 tick 调一次。candidates 只需在拿到候选集时传一次（之后可传空）。
    // grounded / vz / ducking 来自 LocalGameState；vz 用于排除跳跃与下落。
    CalibPhase Feed(uintptr_t pawn, const std::vector<Triple>& candidates, bool grounded, float vz,
                    bool ducking);

    CalibPhase Phase() const { return status_.phase; }
    bool Locked() const { return status_.phase == CalibPhase::Locked && status_.offset >= 0; }
    int Offset() const { return status_.offset; }
    const CalibStatus& Status() const { return status_; }

    // 锁定值作废（换图 / 版本变更 / 基线漂移），回到 WaitStand。
    void Invalidate(const char* reason);

private:
    void ResetWindows();
    bool SampleAll(uintptr_t pawn);
    bool AllStable(float* meanOut);
    void EnterFail(const char* reason);
    void Restart(const char* reason);

    CalibSettings settings_{};
    CalibStatus status_{};
    std::vector<Triple> candidates_;
    std::vector<std::vector<float>> windows_;
    std::vector<Triple> stand_{};
    bool haveStand_ = false;
    int revalidateCounter_ = 0;
};
} // namespace feel::eye
