#include "engine_bob.h"

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <vector>

#include "hook_engine.h"
#include "log.h"

namespace feel::ebob
{
namespace
{
constexpr int kRing = 256;

struct RefHit
{
    uintptr_t at = 0;
    int anchor = -1;
};

struct Candidate
{
    uintptr_t function = 0;
    int refs = 0;
    int anchors = 0;
    int score = 0;
};

struct Entry
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float speed = 0.0f;
};

std::atomic<bool> g_active{false};
Settings g_settings{};
Status g_status{};
std::vector<Candidate> g_candidates;
int g_candidateIndex = -1;
hook::CallHook g_hook;
void* g_originalTarget = nullptr;

Entry g_ring[kRing];
int g_ringCount = 0;
int g_ringHead = 0;

std::atomic<long> g_calls{0};
std::atomic<unsigned long long> g_lastCallMs{0};
std::atomic<float> g_speed{0.0f};
std::atomic<int> g_captureArg{-1};

float g_ema[3] = {};
bool g_emaInit = false;
float g_latest[3] = {};
bool g_latestSet = false;

const char* g_state = "idle";

void ResetSampling()
{
    g_ringCount = 0;
    g_ringHead = 0;
    g_calls.store(0);
    g_emaInit = false;
    g_ema[0] = g_ema[1] = g_ema[2] = 0.0f;
    g_latestSet = false;
    g_captureArg.store(-1);
}

// 抓「指向 3 个 float 的那个参数」。bob 函数的签名在不同版本里可能是
// (this, Vector&) 也可能多几个参数，所以逐个试，第一个「像向量」的就收。
bool CaptureFrom(void* pointer, float* values)
{
    if (!pointer) return false;
    if (!hook::ReadBytes(reinterpret_cast<uintptr_t>(pointer), values, sizeof(float) * 3)) return false;
    return PlausibleVector(values);
}

void __fastcall Detour(void* a1, void* a2, void* a3, void* a4)
{
    g_calls.fetch_add(1, std::memory_order_relaxed);
    g_lastCallMs.store(GetTickCount64(), std::memory_order_relaxed);
    float values[3] = {};
    void* captured = nullptr;
    void* const order[4] = {a2, a3, a4, a1};
    for (int i = 0; i < 4; ++i)
    {
        if (CaptureFrom(order[i], values))
        {
            captured = order[i];
            g_captureArg.store(i == 3 ? 0 : i + 1, std::memory_order_relaxed);
            break;
        }
    }
    if (!captured)
    {
        if (g_hook.OriginalTarget()) g_hook.CallOriginal<void (*)(void*, void*, void*, void*)>(a1, a2, a3, a4);
        return;
    }

    if (!g_emaInit)
    {
        g_ema[0] = values[0];
        g_ema[1] = values[1];
        g_ema[2] = values[2];
        g_emaInit = true;
    }
    // 直流去除：bob 是叠加在静止眼位（z≈64）上的抖动，EMA 就是那个「静止眼位」。
    constexpr float kAlpha = 0.01f;
    for (int i = 0; i < 3; ++i) g_ema[i] += (values[i] - g_ema[i]) * kAlpha;
    g_latest[0] = values[0] - g_ema[0];
    g_latest[1] = values[1] - g_ema[1];
    g_latest[2] = values[2] - g_ema[2];
    g_latestSet = true;

    Entry& slot = g_ring[g_ringHead];
    slot.x = g_latest[0];
    slot.y = g_latest[1];
    slot.z = g_latest[2];
    slot.speed = g_speed.load(std::memory_order_relaxed);
    g_ringHead = (g_ringHead + 1) % kRing;
    if (g_ringCount < kRing) ++g_ringCount;

    if (g_hook.OriginalTarget()) g_hook.CallOriginal<void (*)(void*, void*, void*, void*)>(a1, a2, a3, a4);
}

bool InstallNext();

// 校验不通过就换下一个候选（最多 maxCandidates 个）。
void RejectCandidate(const char* reason)
{
    if (g_settings.log)
    {
        Log("[ebob] 候选 0x%llX 校验不通过（%s），换下一个",
            static_cast<unsigned long long>(g_status.function), reason);
    }
    g_hook.Restore();
    g_status.hooked = false;
    g_state = "rejected";
    InstallNext();
}

bool InstallNext()
{
    for (int attempt = 0; attempt < g_settings.maxCandidates; ++attempt)
    {
        ++g_candidateIndex;
        if (g_candidateIndex >= static_cast<int>(g_candidates.size())) break;
        const Candidate& candidate = g_candidates[g_candidateIndex];
        const std::vector<uintptr_t> callers = hook::FindCallersOf(candidate.function, 8);
        if (callers.empty())
        {
            if (g_settings.log)
            {
                Log("[ebob] 候选 0x%llX 没有 E8 调用点（可能是内联/虚调用），跳过",
                    static_cast<unsigned long long>(candidate.function));
            }
            continue;
        }
        if (g_hook.Attach(callers.front(), reinterpret_cast<void*>(&Detour)) != hook::Status::Ok)
        {
            if (g_settings.log)
            {
                Log("[ebob] 调用点 0x%llX 挂钩失败（%s），跳过",
                    static_cast<unsigned long long>(callers.front()),
                    hook::StatusText(hook::Status::BadCallSite));
            }
            continue;
        }
        ResetSampling();
        g_status.hooked = true;
        g_status.function = candidate.function;
        g_status.callSite = callers.front();
        g_state = "probing";
        if (g_settings.log)
        {
            Log("[ebob] 已挂钩候选 0x%llX（anchors=%d refs=%d）调用点 0x%llX，开始行为校验",
                static_cast<unsigned long long>(candidate.function), candidate.anchors, candidate.refs,
                static_cast<unsigned long long>(callers.front()));
        }
        return true;
    }
    g_status.hooked = false;
    g_state = "rejected";
    if (g_settings.log) Log("[ebob] 没有可用候选，采样层停用（相机 bob 退回 vbob 自算相位）");
    return false;
}

void Snapshot(float* values, float* speeds, int capacity, int& count)
{
    count = 0;
    for (int i = 0; i < g_ringCount && count < capacity; ++i)
    {
        // 从最旧到最新
        const int index = (g_ringHead - g_ringCount + i + kRing * 2) % kRing;
        values[count] = g_ring[index].z;
        speeds[count] = g_ring[index].speed;
        ++count;
    }
}
} // namespace

bool PlausibleVector(const float* values)
{
    if (!values) return false;
    bool anyNonZero = false;
    for (int i = 0; i < 3; ++i)
    {
        const float value = values[i];
        if (!(value == value)) return false;      // NaN
        if (value > 1.0e4f || value < -1.0e4f) return false;
        if (value != 0.0f) anyNonZero = true;
    }
    return anyNonZero;
}

void ProjectHorizontal(float dx, float dy, float yawDegrees, float& forward, float& side)
{
    const float radians = yawDegrees * 3.14159265358979f / 180.0f;
    const float cy = std::cos(radians);
    const float sy = std::sin(radians);
    forward = dx * cy + dy * sy;
    side = dx * sy - dy * cy; // 正 = 向左（与 csgo_movement 的 RightOfYaw 一致）
}

void SplitAmplitude(const float* values, const float* speeds, int count, float stillSpeed, float moveSpeed,
                    float& stillAmplitude, float& moveAmplitude)
{
    stillAmplitude = 0.0f;
    moveAmplitude = 0.0f;
    float stillMin = 0.0f, stillMax = 0.0f, moveMin = 0.0f, moveMax = 0.0f;
    int stillCount = 0, moveCount = 0;
    for (int i = 0; i < count; ++i)
    {
        const float value = values[i];
        const float speed = speeds[i];
        if (speed <= stillSpeed)
        {
            if (stillCount == 0)
            {
                stillMin = stillMax = value;
            }
            else
            {
                stillMin = (std::min)(stillMin, value);
                stillMax = (std::max)(stillMax, value);
            }
            ++stillCount;
        }
        else if (speed >= moveSpeed)
        {
            if (moveCount == 0)
            {
                moveMin = moveMax = value;
            }
            else
            {
                moveMin = (std::min)(moveMin, value);
                moveMax = (std::max)(moveMax, value);
            }
            ++moveCount;
        }
    }
    if (stillCount >= 2) stillAmplitude = stillMax - stillMin;
    if (moveCount >= 2) moveAmplitude = moveMax - moveMin;
}

bool Start(const ModuleInfo& client, const Anchor* anchors, int anchorCount, const Settings& settings)
{
    Stop();
    g_settings = settings;
    g_status = Status{};
    g_state = "idle";
    if (!settings.enabled)
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "未启用");
        return false;
    }
    if (!client || !anchors || anchorCount <= 0)
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "没有 ConVar 锚点（cvar 绑定失败？）");
        if (settings.log) Log("[ebob] %s", g_status.message);
        return false;
    }

    // 锚点去重
    std::vector<uintptr_t> targets;
    std::vector<const char*> names;
    for (int i = 0; i < anchorCount; ++i)
    {
        if (!anchors[i].target) continue;
        if (std::find(targets.begin(), targets.end(), anchors[i].target) != targets.end()) continue;
        targets.push_back(anchors[i].target);
        names.push_back(anchors[i].name);
    }
    g_status.anchors = static_cast<int>(targets.size());
    if (targets.empty())
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "所有锚点都是 0");
        if (settings.log) Log("[ebob] %s", g_status.message);
        return false;
    }

    const std::vector<uintptr_t> refs = hook::FindRipRefsToAny(client, targets.data(), targets.size(), 8192);
    g_status.refs = static_cast<int>(refs.size());
    if (refs.empty())
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "%zu 个 ConVar 锚点在 .text 里没有 RIP 引用",
                      targets.size());
        if (settings.log) Log("[ebob] %s", g_status.message);
        return false;
    }

    // 引用点 -> 所属函数 -> 命中几个不同锚点
    std::vector<Candidate> candidates;
    for (size_t i = 0; i < refs.size(); ++i)
    {
        const uintptr_t at = refs[i];
        uintptr_t target = 0;
        int32_t displacement = 0;
        if (!hook::ReadBytes(at, &displacement, sizeof(displacement))) continue;
        target = at + 4 + static_cast<uintptr_t>(static_cast<int64_t>(displacement));
        const auto found = std::find(targets.begin(), targets.end(), target);
        if (found == targets.end()) continue;
        const int anchorIndex = static_cast<int>(found - targets.begin());
        (void)anchorIndex;
        const uintptr_t function = hook::GuessFunctionStart(at, 0x2000);
        if (!function) continue;
        auto existing = std::find_if(candidates.begin(), candidates.end(),
                                     [&](const Candidate& c) { return c.function == function; });
        if (existing == candidates.end())
        {
            Candidate candidate{};
            candidate.function = function;
            candidate.refs = 1;
            candidate.anchors = 1;
            candidates.push_back(candidate);
        }
        else
        {
            ++existing->refs;
            // 同一个锚点被引用多次不算「多命中一个 cvar」
            existing->anchors = (std::min)(existing->refs, g_status.anchors);
        }
    }
    for (auto& candidate : candidates) candidate.score = candidate.anchors * 3 + candidate.refs;
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& left, const Candidate& right) { return left.score > right.score; });
    g_candidates = candidates;
    g_status.candidates = static_cast<int>(candidates.size());
    if (g_candidates.empty())
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "引用点都没归到函数起点");
        if (settings.log) Log("[ebob] %s", g_status.message);
        return false;
    }

    g_candidateIndex = -1;
    if (!InstallNext())
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "%d 个候选都装不上",
                      static_cast<int>(candidates.size()));
        return false;
    }
    g_active.store(true);
    hook::NoteHookInstalled(true);
    std::snprintf(g_status.message, sizeof(g_status.message), "候选 %d 个，正在校验 0x%llX",
                  g_status.candidates, static_cast<unsigned long long>(g_status.function));
    return true;
}

void Stop()
{
    g_active.store(false);
    if (g_hook.Active())
    {
        g_hook.Restore();
        hook::NoteHookInstalled(false);
        if (g_settings.log) Log("[ebob] 已还原调用点 0x%llX", static_cast<unsigned long long>(g_status.callSite));
    }
    g_status.hooked = false;
    g_status.callSite = 0;
    g_status.function = 0;
    g_candidates.clear();
    g_candidateIndex = -1;
    g_state = "idle";
}

Sample Poll(float yawDegrees, float speed)
{
    Sample sample{};
    sample.calls = g_calls.load(std::memory_order_relaxed);
    sample.state = g_state;
    g_speed.store(speed, std::memory_order_relaxed);
    if (!g_active.load(std::memory_order_relaxed)) return sample;

    float values[kRing];
    float speeds[kRing];
    int count = 0;
    Snapshot(values, speeds, kRing, count);
    SplitAmplitude(values, speeds, count, g_settings.stillSpeed, g_settings.moveSpeed, sample.stillAmp,
                   sample.moveAmp);

    if (count < g_settings.minSamples)
    {
        g_state = "probing";
        sample.state = g_state;
        return sample;
    }

    const bool separated = sample.moveAmp >= g_settings.moveAmplitude && sample.stillAmp <= g_settings.stillAmplitude;
    if (separated)
    {
        if (g_state != "accepted" && g_settings.log)
        {
            Log("[ebob] 校验通过：静止峰峰 %.3f <= %.3f，移动峰峰 %.3f >= %.3f（候选 0x%llX）", sample.stillAmp,
                g_settings.stillAmplitude, sample.moveAmp, g_settings.moveAmplitude,
                static_cast<unsigned long long>(g_status.function));
        }
        g_state = "accepted";
    }
    else if (sample.calls > static_cast<long>(g_settings.minSamples) * 24)
    {
        // 观察够了还是分不开：换候选（不同函数可能只是读了 cvar，不是 bob 本体）
        RejectCandidate("振幅分不开");
        return sample;
    }
    else
    {
        g_state = "measuring";
    }
    sample.state = g_state;

    if (!g_latestSet) return sample;
    const unsigned long long now = GetTickCount64();
    const unsigned long long last = g_lastCallMs.load(std::memory_order_relaxed);
    const bool fresh = last != 0 && (now - last) <= static_cast<unsigned long long>(g_settings.freshnessSeconds * 1000.0f);
    sample.valid = fresh && g_state == "accepted";
    sample.rawUp = g_latest[2];
    sample.up = g_latest[2];
    ProjectHorizontal(g_latest[0], g_latest[1], yawDegrees, sample.fwd, sample.side);
    return sample;
}

Status Get()
{
    g_status.calls = g_calls.load();
    g_status.captureArg = g_captureArg.load();
    return g_status;
}

const char* Describe(const Status& status)
{
    static char buffer[288];
    std::snprintf(buffer, sizeof(buffer), "anchors=%d refs=%d cand=%d hooked=%d fn=0x%llX site=0x%llX arg=%d calls=%ld %s",
                  status.anchors, status.refs, status.candidates, status.hooked ? 1 : 0,
                  static_cast<unsigned long long>(status.function), static_cast<unsigned long long>(status.callSite),
                  status.captureArg, status.calls, status.message);
    return buffer;
}
} // namespace feel::ebob
