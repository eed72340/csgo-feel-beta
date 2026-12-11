#pragma once

namespace feel
{
// 渲染帧同步点：接管 IDXGISwapChain::Present。
//
// 为什么需要它：
//   工作线程按 2ms 轮询写 viewmodel_offset_x/z，写入时刻和引擎的「每帧动画更新 →
//   视图模型求值」完全无关，可能正好落在两次读取之间，表现为偶发的一帧抖动。
//   Present 是渲染线程每帧必经的位置，在这里写入等于「帧边界提交」，不会撕裂。
//
// 实现方式：
//   创建一次性 D3D11 swapchain，拿到 dxgi.dll 里共享的 vtable，把 Present / Present1
//   两个槽位换成我们的函数。进程里所有 swapchain（包括游戏自己的）都用同一张表，
//   所以不需要扫描或定位游戏的 swapchain 对象，也不用 inline hook。
//
// 失败即降级（返回 false）：Vulkan 渲染、没有 D3D11、或 vtable 保护失败时，
// 调用方继续用原来的工作线程直接写入，行为与之前一致。
using FrameTickFn = void (*)();

bool FrameHookStart();
void FrameHookStop();
bool FrameHookActive();

// Present 是否真的被调用过。用于看门狗：钩子装上但 3 秒内从未被调用
// （例如游戏走 Vulkan / D3D12）时，调用方必须退回工作线程直接写。
bool FrameHookFired();

void FrameHookSetTick(FrameTickFn fn);
} // namespace feel
