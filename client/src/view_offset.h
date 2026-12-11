#pragma once

// view_offset.h —— 相机 / 后坐共用的「视角附加偏移」信箱（两个独立槽位，读时相加）。
//
// 写方：camera_hook（落地冲击/横移 roll）、recoil_hook（后坐补偿）。
// 读方：prediction_hook 的 usercmd 写入路径（把偏移加进 viewangles 交给引擎），
//       或者将来接上的 eye-angle 写入点。
// 跨线程（2ms 工作线程 → CreateMove 线程）用 atomic，无锁。

#include <atomic>

namespace feel::view
{
enum class Slot
{
    Camera = 0,
    Recoil = 1,
    Count = 2,
};

struct Additive
{
    float pitch = 0;
    float yaw = 0;
    float roll = 0;
};

namespace detail
{
struct Entry
{
    std::atomic<float> pitch{0.0f};
    std::atomic<float> yaw{0.0f};
    std::atomic<float> roll{0.0f};
};

inline Entry g_slots[static_cast<int>(Slot::Count)];
} // namespace detail

inline void Set(Slot slot, float pitch, float yaw, float roll)
{
    auto& entry = detail::g_slots[static_cast<int>(slot)];
    entry.pitch.store(pitch, std::memory_order_relaxed);
    entry.yaw.store(yaw, std::memory_order_relaxed);
    entry.roll.store(roll, std::memory_order_relaxed);
}

inline Additive Get(Slot slot)
{
    auto& entry = detail::g_slots[static_cast<int>(slot)];
    return Additive{entry.pitch.load(std::memory_order_relaxed),
                    entry.yaw.load(std::memory_order_relaxed),
                    entry.roll.load(std::memory_order_relaxed)};
}

inline Additive Sum()
{
    Additive total{};
    for (int i = 0; i < static_cast<int>(Slot::Count); ++i)
    {
        const Additive part = Get(static_cast<Slot>(i));
        total.pitch += part.pitch;
        total.yaw += part.yaw;
        total.roll += part.roll;
    }
    return total;
}

inline void Clear()
{
    for (int i = 0; i < static_cast<int>(Slot::Count); ++i)
    {
        Set(static_cast<Slot>(i), 0.0f, 0.0f, 0.0f);
    }
}

} // namespace feel::view
