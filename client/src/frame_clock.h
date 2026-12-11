#pragma once

// frame_clock.h —— 渲染帧计数（不依赖 D3D 头文件）。
//
// frame_hook 在每次真正被 Present 调用时 Advance()；探针用它判断「观察了
// 多少真实渲染帧」，而不是按 16ms 假设 60fps。没有渲染钩子时计数不动，
// 调用方自动退回按时间估算。
//
// inline 变量（C++17）让 DLL 和 host 测试共用同一份计数器，host 测试可以
// 直接调 Advance() 模拟帧，不需要链接 d3d11。

#include <atomic>
#include <cstdint>

namespace feel::frame
{
inline std::atomic<uint64_t> g_count{0};

inline void Advance(uint64_t amount = 1)
{
    g_count.fetch_add(amount, std::memory_order_relaxed);
}

inline uint64_t Count()
{
    return g_count.load(std::memory_order_relaxed);
}
} // namespace feel::frame
