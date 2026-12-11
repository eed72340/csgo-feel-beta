#include "eye_offset.h"

#include "hook_engine.h"
#include "log.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>

namespace feel::eye
{
namespace
{
Settings g_settings{};
bool g_active = false;
float g_lastApplied = 0.0f;
uintptr_t g_pawn = 0;

bool Finite(float v) { return std::isfinite(v); }
} // namespace

bool ScanTriples(uintptr_t base, size_t bytes, std::vector<Triple>& out, size_t maxOut)
{
    out.clear();
    if (!base || bytes < 12)
    {
        return false;
    }
    std::vector<uint8_t> buffer(bytes);
    if (!hook::ReadBytes(base, buffer.data(), bytes))
    {
        return false;
    }
    const auto* raw = reinterpret_cast<const float*>(buffer.data());
    const size_t floats = bytes / 4;
    for (size_t i = 0; i + 2 < floats; ++i)
    {
        const float x = raw[i];
        const float y = raw[i + 1];
        const float z = raw[i + 2];
        if (!Finite(x) || !Finite(y) || !Finite(z)) continue;
        if (std::fabs(x) > 0.75f || std::fabs(y) > 0.75f) continue;
        if (z < 20.0f || z > 90.0f) continue;
        out.push_back(Triple{static_cast<int>(i * 4), x, y, z});
        if (out.size() >= maxOut) break;
    }
    return true;
}

int DiffStandCrouch(const std::vector<Triple>& stand, const std::vector<Triple>& crouch,
                    float minDrop, float maxDrop, float* outDrop)
{
    int best = -1;
    float bestDrop = 0.0f;
    int matches = 0;
    for (const auto& a : stand)
    {
        for (const auto& b : crouch)
        {
            if (a.offset != b.offset) continue;
            if (std::fabs(a.x - b.x) > 0.5f || std::fabs(a.y - b.y) > 0.5f) continue;
            const float drop = a.z - b.z;
            if (drop < minDrop || drop > maxDrop) continue;
            best = a.offset;
            bestDrop = drop;
            ++matches;
        }
    }
    if (matches != 1)
    {
        return -1; // 0 个 = 没抓到；多个 = 歧义，不猜
    }
    if (outDrop) *outDrop = bestDrop;
    return best;
}

bool ReadZ(uintptr_t pawn, int offset, float& z)
{
    if (!pawn || offset < 0) return false;
    return hook::ReadBytes(pawn + static_cast<uintptr_t>(offset) + 8, &z, sizeof(z)) && Finite(z);
}

bool WriteZ(uintptr_t pawn, int offset, float z)
{
    if (!pawn || offset < 0 || !Finite(z)) return false;
    return hook::WriteProtected(reinterpret_cast<void*>(pawn + static_cast<uintptr_t>(offset) + 8), &z,
                                sizeof(z));
}

bool Start(const Settings& settings)
{
    g_settings = settings;
    g_active = settings.enabled;
    g_lastApplied = 0.0f;
    g_pawn = 0;
    if (!g_active) return false;
    if (settings.offset < 0)
    {
        Log("[eye] 视线偏移未标定（viewoffset_offset<0）：相机 bob 只算不写。"
            "标定方法：站 / 蹲各取一次 eye::ScanTriples 快照，跑 DiffStandCrouch");
        return true;
    }
    Log("[eye] 视线偏移写入已启用：offset=0x%X gain=%.2f maxDelta=%.1fu", settings.offset,
        settings.gain, settings.maxDelta);
    return true;
}

void Stop()
{
    // 把最后一帧加的偏移收回去，避免把「我们写过的值」留给引擎。
    if (g_pawn && g_settings.offset >= 0 && g_lastApplied != 0.0f)
    {
        float z = 0.0f;
        if (ReadZ(g_pawn, g_settings.offset, z))
        {
            WriteZ(g_pawn, g_settings.offset, z - g_lastApplied);
        }
    }
    g_active = false;
    g_lastApplied = 0.0f;
    g_pawn = 0;
}

bool Active() { return g_active; }
int Offset() { return g_settings.offset; }
float LastApplied() { return g_lastApplied; }

void Reset()
{
    if (g_pawn && g_settings.offset >= 0 && g_lastApplied != 0.0f)
    {
        float z = 0.0f;
        if (ReadZ(g_pawn, g_settings.offset, z)) WriteZ(g_pawn, g_settings.offset, z - g_lastApplied);
    }
    g_lastApplied = 0.0f;
}

float Tick(uintptr_t pawn, float delta)
{
    if (!g_active || g_settings.offset < 0 || !pawn) return 0.0f;

    // 换 pawn（换局 / 重生）时先把旧 pawn 的偏移收回去，再从新 pawn 重新起算。
    if (pawn != g_pawn)
    {
        Reset();
        g_pawn = pawn;
    }

    float read = 0.0f;
    if (!ReadZ(pawn, g_settings.offset, read)) return 0.0f;

    const float base = UpdateBase(read, g_lastApplied);
    float applied = std::clamp(delta * g_settings.gain, -g_settings.maxDelta, g_settings.maxDelta);
    if (base + applied < 8.0f || base + applied > 120.0f)
    {
        applied = 0.0f; // 基线不合理 = 标定错了，立刻停止写
    }
    const float target = base + applied;
    if (!WriteZ(pawn, g_settings.offset, target)) return 0.0f;
    g_lastApplied = applied;
    return target;
}


const char* CalibPhaseName(CalibPhase phase)
{
    switch (phase)
    {
    case CalibPhase::Idle: return "idle";
    case CalibPhase::WaitStand: return "wait-stand";
    case CalibPhase::WaitCrouch: return "wait-crouch";
    case CalibPhase::Locked: return "locked";
    case CalibPhase::Failed: return "failed";
    }
    return "?";
}

void Calibrator::Begin(const CalibSettings& settings)
{
    settings_ = settings;
    status_ = CalibStatus{};
    status_.phase = CalibPhase::WaitStand;
    status_.reason = "waiting for a stable stand window";
    candidates_.clear();
    windows_.clear();
    stand_.clear();
    haveStand_ = false;
    revalidateCounter_ = 0;
}

void Calibrator::End()
{
    status_ = CalibStatus{};
    candidates_.clear();
    windows_.clear();
    stand_.clear();
    haveStand_ = false;
}

void Calibrator::ResetWindows()
{
    for (auto& window : windows_) window.clear();
    status_.stableTicks = 0;
}

void Calibrator::Invalidate(const char* reason)
{
    const int offset = status_.offset;
    status_ = CalibStatus{};
    status_.offset = -1;
    status_.phase = CalibPhase::WaitStand;
    status_.reason = reason ? reason : "invalidated";
    status_.attempts = 0;
    status_.candidates = static_cast<int>(candidates_.size());
    (void)offset;
    ResetWindows();
    haveStand_ = false;
}

void Calibrator::EnterFail(const char* reason)
{
    status_.phase = CalibPhase::Failed;
    status_.reason = reason;
    status_.ticks = 0;
}

void Calibrator::Restart(const char* reason)
{
    ++status_.attempts;
    if (status_.attempts >= settings_.maxAttempts)
    {
        EnterFail(reason);
        return;
    }
    status_.phase = CalibPhase::WaitStand;
    status_.reason = reason;
    status_.ticks = 0;
    status_.stableTicks = 0;
    status_.standZ = 0.0f;
    status_.crouchZ = 0.0f;
    status_.drop = 0.0f;
    haveStand_ = false;
    stand_.clear();
    ResetWindows();
}

bool Calibrator::SampleAll(uintptr_t pawn)
{
    const int count = static_cast<int>(candidates_.size());
    if (count <= 0) return false;
    if (static_cast<int>(windows_.size()) != count) windows_.assign(count, {});
    const size_t cap = static_cast<size_t>((std::max)(1, settings_.plateauTicks));
    const float applied = LastApplied();
    bool any = false;
    for (int i = 0; i < count; ++i)
    {
        float z = 0.0f;
        if (!ReadZ(pawn, candidates_[static_cast<size_t>(i)].offset, z))
        {
            windows_[static_cast<size_t>(i)].clear();
            continue;
        }
        // 扣掉我们自己写进去的量，否则 bob 会被当成引擎状态。
        const float base = z - applied;
        auto& window = windows_[static_cast<size_t>(i)];
        window.push_back(base);
        if (window.size() > cap) window.erase(window.begin());
        any = true;
    }
    return any;
}

bool Calibrator::AllStable(float* meanOut)
{
    const size_t need = static_cast<size_t>((std::max)(1, settings_.plateauTicks));
    if (windows_.empty()) return false;
    float sumAll = 0.0f;
    int counted = 0;
    for (const auto& window : windows_)
    {
        if (window.size() < need) return false;
        const auto bounds = std::minmax_element(window.begin(), window.end());
        if (*bounds.second - *bounds.first > settings_.tolerance) return false;
        for (float value : window) sumAll += value;
        counted += static_cast<int>(window.size());
    }
    status_.stableTicks = static_cast<int>(need);
    if (meanOut && counted > 0) *meanOut = sumAll / static_cast<float>(counted);
    return true;
}

CalibPhase Calibrator::Feed(uintptr_t pawn, const std::vector<Triple>& candidates, bool grounded, float vz,
                            bool ducking)
{
    if (status_.phase == CalibPhase::Idle || status_.phase == CalibPhase::Failed) return status_.phase;
    if (!pawn) return status_.phase;

    if (!candidates.empty())
    {
        bool changed = candidates.size() != candidates_.size();
        if (!changed)
        {
            for (size_t i = 0; i < candidates.size(); ++i)
            {
                if (candidates[i].offset != candidates_[i].offset) { changed = true; break; }
            }
        }
        if (changed)
        {
            candidates_ = candidates;
            status_.candidates = static_cast<int>(candidates_.size());
            windows_.assign(candidates_.size(), {});
            status_.stableTicks = 0;
        }
    }

    if (candidates_.empty())
    {
        status_.reason = "no eye-offset candidates";
        return status_.phase;
    }

    ++status_.ticks;
    const bool airborne = !grounded || std::fabs(vz) > 5.0f;

    if (status_.phase == CalibPhase::WaitStand)
    {
        if (airborne || ducking)
        {
            ResetWindows();
            status_.reason = airborne ? "airborne: stand window dropped" : "still ducking";
            if (status_.ticks > settings_.timeoutTicks) Restart("timeout waiting for stand");
            return status_.phase;
        }
        if (!SampleAll(pawn))
        {
            status_.reason = "cannot read eye-offset candidates";
            return status_.phase;
        }
        float mean = 0.0f;
        if (!AllStable(&mean))
        {
            status_.reason = "stand window not stable yet";
            if (status_.ticks > settings_.timeoutTicks) Restart("timeout waiting for stand plateau");
            return status_.phase;
        }
        // 平台成立：把每个候选的 z 快照下来（用窗口均值，抗单帧噪声）。
        stand_.clear();
        for (size_t i = 0; i < candidates_.size(); ++i)
        {
            const auto& window = windows_[i];
            float sum = 0.0f;
            for (float value : window) sum += value;
            Triple triple = candidates_[i];
            triple.z = sum / static_cast<float>(window.size());
            stand_.push_back(triple);
        }
        const bool plausible =
            std::any_of(stand_.begin(), stand_.end(), [this](const Triple& t) {
                return t.z >= settings_.minStandZ && t.z <= settings_.maxStandZ;
            });
        if (!plausible)
        {
            Restart("stand snapshot has no plausible eye height");
            return status_.phase;
        }
        haveStand_ = true;
        status_.standZ = stand_.empty() ? 0.0f : stand_.front().z;
        status_.phase = CalibPhase::WaitCrouch;
        status_.ticks = 0;
        status_.reason = "stand plateau captured; hold crouch";
        ResetWindows();
        return status_.phase;
    }

    if (status_.phase == CalibPhase::WaitCrouch)
    {
        if (airborne)
        {
            ResetWindows();
            status_.reason = "airborne: crouch window dropped";
            if (status_.ticks > settings_.timeoutTicks) Restart("timeout waiting for crouch");
            return status_.phase;
        }
        if (!ducking)
        {
            ResetWindows();
            status_.reason = "waiting for crouch key";
            if (status_.ticks > settings_.timeoutTicks) Restart("timeout waiting for crouch");
            return status_.phase;
        }
        if (!SampleAll(pawn))
        {
            status_.reason = "cannot read eye-offset candidates";
            return status_.phase;
        }
        if (!AllStable(nullptr))
        {
            status_.reason = "crouch window not stable yet";
            if (status_.ticks > settings_.timeoutTicks) Restart("timeout waiting for crouch plateau");
            return status_.phase;
        }
        std::vector<Triple> crouch;
        crouch.reserve(candidates_.size());
        for (size_t i = 0; i < candidates_.size(); ++i)
        {
            const auto& window = windows_[i];
            float sum = 0.0f;
            for (float value : window) sum += value;
            Triple triple = candidates_[i];
            triple.z = sum / static_cast<float>(window.size());
            crouch.push_back(triple);
        }
        float drop = 0.0f;
        const int offset =
            haveStand_ ? DiffStandCrouch(stand_, crouch, settings_.minDrop, settings_.maxDrop, &drop) : -1;
        if (offset < 0)
        {
            Restart("stand/crouch diff is missing or ambiguous");
            return status_.phase;
        }
        status_.offset = offset;
        status_.drop = drop;
        status_.crouchZ = 0.0f;
        for (const auto& triple : crouch)
        {
            if (triple.offset == offset) status_.crouchZ = triple.z;
        }
        status_.phase = CalibPhase::Locked;
        status_.ticks = 0;
        status_.reason = "locked from stand/crouch plateau diff";
        revalidateCounter_ = 0;
        return status_.phase;
    }

    // Locked：定期复核基线，漂移就作废重标。
    if (status_.phase == CalibPhase::Locked)
    {
        if (airborne || ducking)
        {
            ResetWindows();
            return status_.phase;
        }
        if (!SampleAll(pawn)) return status_.phase;
        float mean = 0.0f;
        const bool stable = AllStable(&mean);
        if (++revalidateCounter_ < settings_.revalidateTicks || !stable) return status_.phase;
        revalidateCounter_ = 0;
        // 只比较视线偏移那一条的 z。
        float z = 0.0f;
        if (!ReadZ(pawn, status_.offset, z)) return status_.phase;
        const float base = z - LastApplied();
        if (std::fabs(base - status_.standZ) > settings_.driftTolerance)
        {
            // 基线变了（换图/换 pawn/版本差异）：重新标定，但不把尝试次数算成失败。
            status_.offset = -1;
            status_.phase = CalibPhase::WaitStand;
            status_.ticks = 0;
            status_.attempts = 0;
            status_.reason = "baseline drifted; recalibrating";
            haveStand_ = false;
            stand_.clear();
            ResetWindows();
        }
        return status_.phase;
    }

    return status_.phase;
}

} // namespace feel::eye
