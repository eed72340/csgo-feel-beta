#define NOMINMAX
#include "anim_hook.h"

#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <memory>
#include <string>
#include <vector>

#include "bone_pose.h"
#include "frame_clock.h"
#include "hook_engine.h"
#include "log.h"
#include "weapon_catalog.h"

namespace feel::bone
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;

Settings g_settings{};
Skeleton g_skeleton{};
uintptr_t g_skeletonOwner = 0;
bool g_active = false;
bool g_playing = false;
float g_time = 0.0f;
float g_duration = 1.13f;
float g_amountDeg = 38.0f;
float g_drop = 9.0f;

// 工作线程（发现 / 切枪事件）与渲染线程（写点回调）共享动画状态。
SRWLOCK g_lock = SRWLOCK_INIT;

float DegToRad(float degrees) { return degrees * (kPi / 180.0f); }

bool Finite(float value) { return std::isfinite(value) && std::fabs(value) < 1.0e6f; }

struct Quat
{
    float x = 0, y = 0, z = 0, w = 1;
};

Quat FromEuler(float pitchDeg, float yawDeg, float rollDeg)
{
    const float hp = DegToRad(pitchDeg) * 0.5f;
    const float hy = DegToRad(yawDeg) * 0.5f;
    const float hr = DegToRad(rollDeg) * 0.5f;
    const float cx = std::cos(hp), sx = std::sin(hp);
    const float cy = std::cos(hy), sy = std::sin(hy);
    const float cz = std::cos(hr), sz = std::sin(hr);
    Quat q{};
    q.w = cx * cy * cz + sx * sy * sz;
    q.x = sx * cy * cz - cx * sy * sz;
    q.y = cx * sy * cz + sx * cy * sz;
    q.z = cx * cy * sz - sx * sy * cz;
    return q;
}

Quat Multiply(const Quat& a, const Quat& b)
{
    Quat q{};
    q.w = a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z;
    q.x = a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y;
    q.y = a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x;
    q.z = a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w;
    return q;
}

void RotateVector(const Quat& q, float& x, float& y, float& z)
{
    // v' = v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v)
    const float cx = q.y * z - q.z * y + q.w * x;
    const float cy = q.z * x - q.x * z + q.w * y;
    const float cz = q.x * y - q.y * x + q.w * z;
    const float nx = x + 2.0f * (q.y * cz - q.z * cy);
    const float ny = y + 2.0f * (q.z * cx - q.x * cz);
    const float nz = z + 2.0f * (q.x * cy - q.y * cx);
    x = nx;
    y = ny;
    z = nz;
}

// CS:GO 的 ACT_VM_DRAW 曲线（与 anim.cpp 的 Shape 同源）：
//   s(t) = -(exp(-2t) * sin(2πt)) / 0.6065307  ->  t=0 与 t=1 严格 0，t≈0.25 取到 -1
// 每根骨的权重衰减：靠根的骨骼几乎不动，末端完全跟随。
// 用 math::Slerp 在「不动」与「全量 delta」之间插值，保证四元数始终单位化。
Quat PerBoneDelta(int boneIndex, int boneCount, const Quat& full)
{
    const float fall = bone::Falloff(boneIndex, boneCount, g_settings.bendStrength);
    const math::Quat blend = math::Slerp(math::Identity(),
                                         math::Quat{full.x, full.y, full.z, full.w}, fall);
    return Quat{blend.x, blend.y, blend.z, blend.w};
}

float Shape(float t)
{
    if (t <= 0.0f || t >= 1.0f)
    {
        return 0.0f;
    }
    return -(std::exp(-2.0f * t) * std::sin(2.0f * kPi * t)) / 0.6065307f;
}

int StrideOf(Layout layout)
{
    switch (layout)
    {
    case Layout::Transform32: return 32;
    case Layout::Transform28: return 28;
    case Layout::Matrix3x4: return 48;
    default: return 0;
    }
}

// 校验：四元数模长接近 1（位置有限）
bool ValidateTransform(uintptr_t base, int count, int stride, bool padded, std::string& evidence)
{
    int checked = 0;
    for (int i = 0; i < count && checked < 4; ++i)
    {
        float pos[3] = {};
        float quat[4] = {};
        const uintptr_t at = base + static_cast<uintptr_t>(i) * static_cast<uintptr_t>(stride);
        if (!hook::ReadBytes(at, pos, sizeof(pos)))
        {
            return false;
        }
        if (!hook::ReadBytes(at + (padded ? 16u : 12u), quat, sizeof(quat)))
        {
            return false;
        }
        for (float value : pos)
        {
            if (!Finite(value))
            {
                return false;
            }
        }
        const float norm = std::sqrt(quat[0] * quat[0] + quat[1] * quat[1] + quat[2] * quat[2] +
                                     quat[3] * quat[3]);
        if (!Finite(norm) || norm < 0.95f || norm > 1.05f)
        {
            return false;
        }
        ++checked;
    }
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "quat_norm ok on %d bones, stride=%d", checked, stride);
    evidence = buffer;
    return checked > 0;
}

// 单骨校验：位置有限 + 四元数模长接近 1。供逐骨计数使用。
bool ValidateOne(uintptr_t at, bool padded)
{
    float pos[3] = {};
    float quat[4] = {};
    if (!hook::ReadBytes(at, pos, sizeof(pos))) return false;
    if (!hook::ReadBytes(at + (padded ? 16u : 12u), quat, sizeof(quat))) return false;
    for (float value : pos)
    {
        if (!Finite(value)) return false;
    }
    const float norm =
        std::sqrt(quat[0] * quat[0] + quat[1] * quat[1] + quat[2] * quat[2] + quat[3] * quat[3]);
    return Finite(norm) && norm >= 0.95f && norm <= 1.05f;
}

// 从首骨往后数到第一根不合法的骨：真实骨骼数常远小于 hint（128），
// 若直接采用 hint，Rotate 会往数组尾部之外写，必须裁剪。
int ProbeBoneCount(uintptr_t base, int stride, bool padded, int limit)
{
    int count = 0;
    while (count < limit && ValidateOne(base + static_cast<uintptr_t>(count) * static_cast<uintptr_t>(stride), padded))
    {
        ++count;
    }
    return count;
}

bool ValidateMatrix(uintptr_t base, int count, std::string& evidence)
{
    int checked = 0;
    for (int i = 0; i < count && checked < 4; ++i)
    {
        float m[12] = {};
        if (!hook::ReadBytes(base + static_cast<uintptr_t>(i) * 48u, m, sizeof(m)))
        {
            return false;
        }
        for (float value : m)
        {
            if (!Finite(value))
            {
                return false;
            }
        }
        const float lx = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        const float ly = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
        const float lz = std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
        if (lx < 0.9f || lx > 1.1f || ly < 0.9f || ly > 1.1f || lz < 0.9f || lz > 1.1f)
        {
            return false;
        }
        ++checked;
    }
    char buffer[160];
    std::snprintf(buffer, sizeof(buffer), "matrix basis unit-length on %d bones", checked);
    evidence = buffer;
    return checked > 0;
}

// ---- 探针跳板：计数后原样转发，不改变任何参数寄存器 ----
constexpr size_t kStubSize = 32;

uint8_t* BuildStub(int slot, std::atomic<uint64_t>* counter, uintptr_t original)
{
    auto* code = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, kStubSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!code)
    {
        return nullptr;
    }
    // slot 只用于外部日志；跳板里不需要它。
    (void)slot;
    size_t at = 0;
    // mov r11, counter（用 r11 而不是 rax：保留 rax/al 给可变参数约定）
    code[at++] = 0x49;
    code[at++] = 0xBB;
    const uintptr_t counterAddress = reinterpret_cast<uintptr_t>(counter);
    std::memcpy(code + at, &counterAddress, 8);
    at += 8;
    // lock inc qword [r11]
    code[at++] = 0xF0;
    code[at++] = 0x49;
    code[at++] = 0xFF;
    code[at++] = 0x03;
    // mov r11, original
    code[at++] = 0x49;
    code[at++] = 0xBB;
    std::memcpy(code + at, &original, 8);
    at += 8;
    // jmp r11
    code[at++] = 0x41;
    code[at++] = 0xFF;
    code[at++] = 0xE3;
    FlushInstructionCache(GetCurrentProcess(), code, at);
    hook::MarkCallTarget(code, at);
    return code;
}

} // namespace

int ProbeMatrixCount(uintptr_t base, int limit)
{
    int count = 0;
    while (count < limit)
    {
        float m[12] = {};
        if (!hook::ReadBytes(base + static_cast<uintptr_t>(count) * 48u, m, sizeof(m))) break;
        bool ok = true;
        for (float value : m)
        {
            if (!Finite(value)) { ok = false; break; }
        }
        if (!ok) break;
        const float lx = std::sqrt(m[0] * m[0] + m[1] * m[1] + m[2] * m[2]);
        const float ly = std::sqrt(m[4] * m[4] + m[5] * m[5] + m[6] * m[6]);
        const float lz = std::sqrt(m[8] * m[8] + m[9] * m[9] + m[10] * m[10]);
        if (lx < 0.9f || lx > 1.1f || ly < 0.9f || ly > 1.1f || lz < 0.9f || lz > 1.1f) break;
        ++count;
    }
    return count;
}

Skeleton Detect(uintptr_t candidate, int boneCountHint)
{
    Skeleton result{};
    if (!candidate)
    {
        return result;
    }
    int count = boneCountHint > 0 && boneCountHint <= 256 ? boneCountHint : 128;

    // 先试 32 字节对齐布局（CS2 的 CTransform 带 16 字节对齐）
    if (ValidateTransform(candidate, count, 32, true, result.evidence))
    {
        result.bones = candidate;
        result.count = ProbeBoneCount(candidate, 32, true, count);
        result.layout = Layout::Transform32;
        return result;
    }
    if (ValidateTransform(candidate, count, 28, false, result.evidence))
    {
        result.bones = candidate;
        result.count = ProbeBoneCount(candidate, 28, false, count);
        result.layout = Layout::Transform28;
        return result;
    }
    if (ValidateMatrix(candidate, count, result.evidence))
    {
        result.bones = candidate;
        result.count = ProbeMatrixCount(candidate, count);
        result.layout = Layout::Matrix3x4;
        return result;
    }
    result.evidence += " (all layouts rejected)";
    return Skeleton{};
}

int Rotate(const Skeleton& skeleton, const Rotation& rotation, const float pivot[3])
{
    if (!skeleton.Valid())
    {
        return 0;
    }
    const int stride = StrideOf(skeleton.layout);
    if (stride <= 0)
    {
        return 0;
    }
    const size_t bytes = static_cast<size_t>(skeleton.count) * static_cast<size_t>(stride);
    if (bytes == 0 || bytes > 256 * 1024)
    {
        return 0;
    }

    // 整段读、整段写：每根骨单独 VirtualProtect 在 60~200 根骨 × 每帧时
    // 是实打实的渲染线程开销，而且中途失败会留下半套姿态。
    // thread_local 复用缓冲，避免渲染线程每帧分配。
    thread_local std::vector<uint8_t> buffer;
    buffer.resize(bytes);
    if (!hook::ReadBytes(skeleton.bones, buffer.data(), bytes))
    {
        return 0;
    }

    const Quat full = FromEuler(rotation.pitchDeg, rotation.yawDeg, rotation.rollDeg);
    for (int i = 0; i < skeleton.count; ++i)
    {
        const Quat delta = PerBoneDelta(i, skeleton.count, full);
        uint8_t* at = buffer.data() + static_cast<size_t>(i) * static_cast<size_t>(stride);
        if (skeleton.layout == Layout::Matrix3x4)
        {
            float m[12] = {};
            std::memcpy(m, at, sizeof(m));
            // 位置列（第 4 列）绕枢轴旋转；旋转基不变（只有整体朝向，故左乘到基向量）
            float px = m[3] - pivot[0];
            float py = m[7] - pivot[1];
            float pz = m[11] - pivot[2];
            RotateVector(delta, px, py, pz);
            m[3] = px + pivot[0];
            m[7] = py + pivot[1];
            m[11] = pz + pivot[2];
            float ax = m[0], ay = m[1], az = m[2];
            float bx = m[4], by = m[5], bz = m[6];
            float cx = m[8], cy = m[9], cz = m[10];
            RotateVector(delta, ax, ay, az);
            RotateVector(delta, bx, by, bz);
            RotateVector(delta, cx, cy, cz);
            m[0] = ax; m[1] = ay; m[2] = az;
            m[4] = bx; m[5] = by; m[6] = bz;
            m[8] = cx; m[9] = cy; m[10] = cz;
            std::memcpy(at, m, sizeof(m));
            continue;
        }

        const bool padded = skeleton.layout == Layout::Transform32;
        const size_t quatOffset = padded ? 16u : 12u;
        float pos[3] = {};
        float quat[4] = {};
        std::memcpy(pos, at, sizeof(pos));
        std::memcpy(quat, at + quatOffset, sizeof(quat));

        float px = pos[0] - pivot[0];
        float py = pos[1] - pivot[1];
        float pz = pos[2] - pivot[2];
        RotateVector(delta, px, py, pz);
        pos[0] = px + pivot[0];
        pos[1] = py + pivot[1];
        pos[2] = pz + pivot[2];

        const Quat child{quat[0], quat[1], quat[2], quat[3]};
        const Quat rotated = Multiply(delta, child);
        quat[0] = rotated.x;
        quat[1] = rotated.y;
        quat[2] = rotated.z;
        quat[3] = rotated.w;

        std::memcpy(at, pos, sizeof(pos));
        std::memcpy(at + quatOffset, quat, sizeof(quat));
    }

    if (!hook::WriteData(reinterpret_cast<void*>(skeleton.bones), buffer.data(), bytes))
    {
        return 0;
    }
    return skeleton.count;
}

namespace
{
// 常驻写点：每个候选对象一个 VmtTable + 一段 stub。对象可能换图后销毁，
// 所以这些对象永不 delete；stub 也保留到进程退出，避免还原失败时留下悬空 vptr。
struct WritePoint
{
    hook::VmtTable table;
    uint8_t* stub = nullptr;
    int id = -1;
};

std::vector<WritePoint*> g_writePoints;
std::atomic<int> g_activeWriteId{-1};
int g_nextWriteId = 1;
uint64_t g_lastFrameMs = 0;

float TickLocked(float dtSeconds)
{
    if (!g_active || !g_playing)
    {
        return 0.0f;
    }
    if (!std::isfinite(dtSeconds) || dtSeconds < 0.0f)
    {
        dtSeconds = 0.0f;
    }
    g_time += std::min(dtSeconds, 0.1f);
    const float t = g_duration > 0.0f ? g_time / g_duration : 1.0f;
    if (t >= 1.0f)
    {
        g_playing = false;
        return 0.0f;
    }
    const float weight = -Shape(t); // 0..1..0
    if (g_settings.rotate && g_skeleton.Valid() && g_settings.slot >= 0)
    {
        float pivot[3] = {};
        if (hook::ReadBytes(g_skeleton.bones, pivot, sizeof(pivot)))
        {
            Rotation rotation{};
            rotation.rollDeg = g_amountDeg * weight;   // 刀/枪的翻转主要发生在 roll 轴
            rotation.pitchDeg = g_amountDeg * 0.35f * weight;
            if (g_settings.translate)
            {
                pivot[2] -= g_drop * weight;
            }
            Rotate(g_skeleton, rotation, pivot);
        }
    }
    return weight;
}

// 渲染线程回调：stub 已经执行完原函数（动画求值），这里只做一次绝对写入。
void OnFrameCallback(int id)
{
    if (id != g_activeWriteId.load(std::memory_order_acquire))
    {
        return;
    }
    const uint64_t nowMs = GetTickCount64();
    AcquireSRWLockExclusive(&g_lock);
    float dt = 0.0f;
    if (g_lastFrameMs && nowMs > g_lastFrameMs)
    {
        dt = static_cast<float>(nowMs - g_lastFrameMs) * 0.001f;
    }
    g_lastFrameMs = nowMs;
    TickLocked(dt);
    ReleaseSRWLockExclusive(&g_lock);
}
} // namespace

bool Start(const Settings& settings)
{
    AcquireSRWLockExclusive(&g_lock);
    g_settings = settings;
    g_active = settings.enabled;
    g_playing = false;
    g_time = 0.0f;
    g_lastFrameMs = 0;
    ReleaseSRWLockExclusive(&g_lock);

    if (!g_active)
    {
        return false;
    }
    if (settings.slot < 0)
    {
        Log("[bone] 未确认 vtable 槽（slot<0）：先跑 ProbeSlots，确认后再开 anim_write=1");
    }
    else if (!settings.writeEnabled)
    {
        Log("[bone] 已确认 slot=%d，但 anim_write=0：只做发现/日志，不写骨骼", settings.slot);
    }
    else
    {
        Log("[bone] 骨骼写入已启用：slot=%d amount=%.1fdeg duration=%.2fs drop=%.1fu",
            settings.slot, settings.amountDeg, settings.duration, settings.dropUnits);
    }
    return true;
}

void Stop()
{
    g_activeWriteId.store(-1, std::memory_order_release);
    AcquireSRWLockExclusive(&g_lock);
    g_active = false;
    g_playing = false;
    g_skeleton = Skeleton{};
    g_skeletonOwner = 0;
    ReleaseSRWLockExclusive(&g_lock);

    DeactivateWritePoints();
}

bool Active() { return g_active; }

void SetSkeleton(const Skeleton& skeleton, uintptr_t owner)
{
    bool ownerChanged = false;
    AcquireSRWLockExclusive(&g_lock);
    ownerChanged = (owner != 0 && owner != g_skeletonOwner);
    g_skeleton = skeleton;
    g_skeletonOwner = owner;
    ReleaseSRWLockExclusive(&g_lock);

    // 换 pawn / 换 viewmodel 后旧写点不能再驱动新骨架，否则同一帧会被写两次。
    if (ownerChanged)
    {
        DeactivateWritePoints();
    }
}

const Skeleton& Current() { return g_skeleton; }

void OnWeaponChanged(int itemDefIndex)
{
    const feel::WeaponClass cls = feel::ClassifyWeapon(static_cast<uint16_t>(itemDefIndex));
    feel::SwitchProfile profile = feel::WeaponCatalog{}.Builtin(cls);
    // 有该武器自己的 legacy ACT_VM_DRAW 实测时长就用它，否则退回逐类基准。
    float sec = 0.0f;
    if (itemDefIndex > 0 &&
        feel::WeaponCatalog::TryGetLegacyDraw(static_cast<uint16_t>(itemDefIndex), sec) && sec > 0.0f)
    {
        profile.duration = sec;
    }

    AcquireSRWLockExclusive(&g_lock);
    if (!g_active)
    {
        ReleaseSRWLockExclusive(&g_lock);
        return;
    }
    g_duration = profile.duration > 0.05f ? profile.duration : g_settings.duration;
    // 刀 / 投掷物的 DRAW 里旋转量最大；枪械主要靠下沉，旋转量按比例缩
    g_amountDeg = g_settings.amountDeg;
    if (cls == feel::WeaponClass::Rifle || cls == feel::WeaponClass::Smg ||
        cls == feel::WeaponClass::Pistol || cls == feel::WeaponClass::Sniper)
    {
        g_amountDeg = g_settings.amountDeg * 0.45f;
    }
    g_drop = g_settings.dropUnits;
    g_playing = true;
    g_time = 0.0f;
    g_lastFrameMs = GetTickCount64();
    const float duration = g_duration;
    const float amount = g_amountDeg;
    ReleaseSRWLockExclusive(&g_lock);

    Log("[bone] 切枪曲线启动：class=%d duration=%.2fs deg=%.1f", static_cast<int>(cls), duration,
        amount);
}

float Tick(float dtSeconds)
{
    AcquireSRWLockExclusive(&g_lock);
    const float weight = TickLocked(dtSeconds);
    ReleaseSRWLockExclusive(&g_lock);
    return weight;
}

bool InstallWritePoint(void** object, int slot)
{
    if (!object || slot < 0 || slot > 95)
    {
        return false;
    }
    if (!g_settings.writeEnabled)
    {
        Log("[bone] 找到 slot=%d，但 anim_write=0：不安装写点（确认后改成 1）", slot);
        return false;
    }

    auto* point = new WritePoint();
    if (point->table.Attach(object, 96) != hook::Status::Ok)
    {
        delete point;
        Log("[bone] 写点安装失败：读不到对象 vtable");
        return false;
    }

    void* original = point->table.Original(slot);
    if (!original)
    {
        point->table.Restore();
        // Attach 期间可能有线程取到过副本 vptr，所以不 delete point（见探针注释）。
        Log("[bone] 写点安装失败：slot=%d 超出 vtable 长度", slot);
        return false;
    }

    point->id = g_nextWriteId++;
    point->stub = static_cast<uint8_t*>(
        hook::BuildCallThenCallbackStub(original, &OnFrameCallback, point->id));
    if (!point->stub)
    {
        point->table.Restore();
        Log("[bone] 写点安装失败：stub 分配失败");
        return false;
    }

    if (!point->table.SetSlot(slot, point->stub))
    {
        point->table.Restore();
        hook::FreeExecutableStub(point->stub);
        Log("[bone] 写点安装失败：slot=%d 写入副本失败", slot);
        return false;
    }

    g_writePoints.push_back(point);
    g_lastFrameMs = GetTickCount64();
    g_activeWriteId.store(point->id, std::memory_order_release);
    Log("[bone] 写入点已安装：slot=%d id=%d original=%p（先调原函数，再写骨骼）", slot,
        point->id, original);
    return true;
}

void DeactivateWritePoints()
{
    g_activeWriteId.store(-1, std::memory_order_release);
    for (auto* point : g_writePoints)
    {
        point->table.Restore();
    }
}

bool WritePointActive()
{
    return g_activeWriteId.load(std::memory_order_acquire) >= 0;
}

bool ProbeSlots(void** object, int firstSlot, int lastSlot, int frames, std::vector<SlotProbe>& out)
{
    out.clear();
    if (!object || firstSlot < 0 || lastSlot < firstSlot || lastSlot > 95 || frames <= 0)
    {
        return false;
    }
    const int count = lastSlot - firstSlot + 1;

    // 探针的资源故意泄漏：还原对象 vptr 时，别的线程可能已经取到了副本指针
    // （或刚跳到 stub 上），立即 delete/free 会让它落到已释放内存。
    // 一次探针约 1~2 KB，进程生命周期内只跑几次，泄漏完全可接受。
    auto* counters = new std::atomic<uint64_t>[static_cast<size_t>(count)];
    for (int i = 0; i < count; ++i)
    {
        counters[static_cast<size_t>(i)].store(0, std::memory_order_relaxed);
    }

    // 一个 VmtTable 同时改所有槽：对象 vptr 只换一次、只还原一次。
    // 之前每个槽一个 VmtHook 会链式复制，正向还原后对象 vptr 仍指向中间副本。
    auto* table = new hook::VmtTable();
    if (table->Attach(object, 96) != hook::Status::Ok)
    {
        delete table;
        delete[] counters;
        Log("[bone] 探针：读不到对象的 vtable，放弃");
        return false;
    }

    int installed = 0;
    for (int i = 0; i < count; ++i)
    {
        const int slot = firstSlot + i;
        void* target = table->Original(slot);
        if (!target)
        {
            continue;
        }
        uint8_t* stub = BuildStub(slot, &counters[static_cast<size_t>(i)],
                                  reinterpret_cast<uintptr_t>(target));
        if (!stub)
        {
            continue;
        }
        if (table->SetSlot(slot, stub))
        {
            ++installed;
        }
        else
        {
            VirtualFree(stub, 0, MEM_RELEASE);
        }
    }

    if (installed == 0)
    {
        table->Restore();
        // 不 delete table / counters：Attach 期间可能已有线程取到 vptr。
        return false;
    }

    // 按真实渲染帧计数等待；没有渲染钩子（计数不动）时 500ms 后退回 60fps 估算。
    const uint64_t startFrames = frame::Count();
    uint64_t endFrames = startFrames;
    bool advancing = false;
    const uint64_t beginMs = GetTickCount64();
    while (GetTickCount64() - beginMs < 5000)
    {
        endFrames = frame::Count();
        if (endFrames > startFrames)
        {
            advancing = true;
        }
        if (advancing && endFrames - startFrames >= static_cast<uint64_t>(frames))
        {
            break;
        }
        if (!advancing && GetTickCount64() - beginMs > 500)
        {
            break;
        }
        Sleep(advancing ? 1 : 5);
    }

    uint64_t measuredFrames = 0;
    if (advancing && endFrames > startFrames)
    {
        measuredFrames = endFrames - startFrames;
    }
    else
    {
        Sleep(static_cast<DWORD>(frames) * 16);
        measuredFrames = static_cast<uint64_t>(frames);
    }
    if (measuredFrames == 0)
    {
        measuredFrames = 1;
    }

    Log("[bone] 探针已装 %d 个槽，观察 %llu 帧（目标 %d 帧%s）", installed,
        static_cast<unsigned long long>(measuredFrames), frames,
        advancing ? "，按渲染帧计数" : "，按 60fps 估算");

    for (int i = 0; i < count; ++i)
    {
        SlotProbe probe{};
        probe.slot = firstSlot + i;
        probe.calls = counters[static_cast<size_t>(i)].load();
        probe.perFrame = probe.calls >= measuredFrames * 8 / 10 &&
                         probe.calls <= measuredFrames * 12 / 10;
        if (probe.calls > 0)
        {
            out.push_back(probe);
        }
    }

    // 只还原对象 vptr；stub / counters / table 故意保留（在途调用可能仍在使用）。
    table->Restore();

    for (const auto& probe : out)
    {
        Log("[bone] slot %d calls=%llu perFrame=%d", probe.slot,
            static_cast<unsigned long long>(probe.calls), probe.perFrame ? 1 : 0);
    }
    return installed > 0;
}

} // namespace feel::bone
