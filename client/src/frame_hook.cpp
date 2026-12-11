#define NOMINMAX
#include "frame_hook.h"

#include "frame_clock.h"
#include "log.h"

#include <windows.h>
#include <d3d11.h>
#include <dxgi.h>
#include <dxgi1_2.h> // IDXGISwapChain1：只有确认了这张接口，槽 22 才是 Present1
#include <atomic>

namespace feel
{
namespace
{
// IUnknown(3) + IDXGIObject(4) + IDXGIDeviceSubObject::GetDevice(1) = 8
constexpr int kPresentSlot = 8;
// IDXGISwapChain 的 8 个方法之后，IDXGISwapChain1 的 Present1。
// 注意：这个槽只有对象**确实是 IDXGISwapChain1** 时才存在。原来的实现无条件读槽 22，
// 对一张只实现到 IDXGISwapChain 的 vtable 就是越界读（旧审查报告 C2）。现在改成：
// 先 QueryInterface(IDXGISwapChain1)，成功才碰槽 22，失败只挂槽 8。
constexpr int kPresent1Slot = 22;
constexpr int kSlotsWithoutPresent1 = 9;  // 0..8
constexpr int kSlotsWithPresent1 = 23;    // 0..22

// 用 void* 表示接口指针：这里只把 this 原样转交给原函数，
// 不需要 dxgi1_x.h 里的 IDXGISwapChain1 / DXGI_PRESENT_PARAMETERS 类型。
using PresentFn = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(void*, UINT, UINT, const void*);
using CreateDeviceAndSwapChainFn = HRESULT(WINAPI*)(
    IDXGIAdapter*, D3D_DRIVER_TYPE, HMODULE, UINT, const D3D_FEATURE_LEVEL*, UINT, UINT,
    const DXGI_SWAP_CHAIN_DESC*, IDXGISwapChain**, ID3D11Device**, D3D_FEATURE_LEVEL*,
    ID3D11DeviceContext**);

std::atomic<PresentFn> g_original{nullptr};
std::atomic<Present1Fn> g_original1{nullptr};
std::atomic<FrameTickFn> g_tick{nullptr};
std::atomic<bool> g_active{false};
std::atomic<bool> g_logged{false};
std::atomic<void**> g_vtable{nullptr};
std::atomic<int> g_slotsProtected{0};

void RunTick()
{
    feel::frame::Advance();

    FrameTickFn fn = g_tick.load(std::memory_order_acquire);
    if (fn) fn();

    // 只在第一次真正被调用时写日志，确认钩子绑定的是游戏的渲染线程。
    if (!g_logged.exchange(true, std::memory_order_relaxed))
        Log("渲染帧钩子：Present 已在渲染线程上被调用");
}

HRESULT STDMETHODCALLTYPE PresentHook(void* self, UINT sync, UINT flags)
{
    RunTick();
    PresentFn fn = g_original.load(std::memory_order_acquire);
    return fn ? fn(self, sync, flags) : E_FAIL;
}

HRESULT STDMETHODCALLTYPE Present1Hook(void* self, UINT sync, UINT flags, const void* params)
{
    RunTick();
    Present1Fn fn = g_original1.load(std::memory_order_acquire);
    return fn ? fn(self, sync, flags, params) : E_FAIL;
}

HWND MakeHiddenWindow()
{
    HINSTANCE instance = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = instance;
    wc.lpszClassName = L"CSGOFeelFrameHook";
    // 类已存在时 RegisterClass 会失败，直接复用即可。
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_OVERLAPPEDWINDOW, 0, 0, 64, 64,
                           nullptr, nullptr, instance, nullptr);
}

// hasPresent1 由调用方用 QueryInterface 证实；false 时绝不读槽 22。
bool PatchVtable(void** vtable, bool hasPresent1)
{
    const int slots = hasPresent1 ? kSlotsWithPresent1 : kSlotsWithoutPresent1;
    DWORD oldProtect = 0;
    if (!VirtualProtect(vtable, sizeof(void*) * slots, PAGE_EXECUTE_READWRITE, &oldProtect))
    {
        Log("渲染帧钩子：vtable 不可写 err=%lu", GetLastError());
        return false;
    }

    PresentFn original = reinterpret_cast<PresentFn>(vtable[kPresentSlot]);
    Present1Fn original1 = hasPresent1 ? reinterpret_cast<Present1Fn>(vtable[kPresent1Slot]) : nullptr;
    if (!original)
    {
        Log("渲染帧钩子：Present 槽位为空，放弃");
        DWORD ignored = 0;
        VirtualProtect(vtable, sizeof(void*) * slots, oldProtect, &ignored);
        return false;
    }

    g_original.store(original, std::memory_order_release);
    InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&vtable[kPresentSlot]),
                               reinterpret_cast<PVOID>(&PresentHook));

    // 老系统 / 精简 DXGI 可能没有 Present1。没有就只挂 Present。
    if (original1)
    {
        g_original1.store(original1, std::memory_order_release);
        InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&vtable[kPresent1Slot]),
                                   reinterpret_cast<PVOID>(&Present1Hook));
    }

    DWORD ignored = 0;
    VirtualProtect(vtable, sizeof(void*) * slots, oldProtect, &ignored);
    g_vtable.store(vtable, std::memory_order_release);
    g_slotsProtected.store(slots, std::memory_order_release);

    Log("渲染帧钩子：vtable=%p slots=%d Present=%p Present1=%p(经 QueryInterface %s)",
        static_cast<void*>(vtable), slots, reinterpret_cast<void*>(original),
        reinterpret_cast<void*>(original1), hasPresent1 ? "确认" : "不存在");
    return true;
}
} // namespace

bool FrameHookStart()
{
    if (g_active.load(std::memory_order_acquire)) return true;
    g_logged.store(false, std::memory_order_relaxed);

    HMODULE d3d11 = LoadLibraryW(L"d3d11.dll");
    if (!d3d11)
    {
        Log("渲染帧钩子：加载 d3d11.dll 失败 err=%lu", GetLastError());
        return false;
    }

    auto create = reinterpret_cast<CreateDeviceAndSwapChainFn>(
        GetProcAddress(d3d11, "D3D11CreateDeviceAndSwapChain"));
    if (!create)
    {
        Log("渲染帧钩子：找不到 D3D11CreateDeviceAndSwapChain");
        return false;
    }

    HWND hwnd = MakeHiddenWindow();
    if (!hwnd)
    {
        Log("渲染帧钩子：创建临时窗口失败 err=%lu", GetLastError());
        return false;
    }

    DXGI_SWAP_CHAIN_DESC desc{};
    desc.BufferCount = 1;
    desc.BufferDesc.Width = 64;
    desc.BufferDesc.Height = 64;
    desc.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.OutputWindow = hwnd;
    desc.SampleDesc.Count = 1;
    desc.Windowed = TRUE;
    desc.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    IDXGISwapChain* swap = nullptr;
    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    D3D_FEATURE_LEVEL level{};

    HRESULT hr = create(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, nullptr, 0,
                        D3D11_SDK_VERSION, &desc, &swap, &device, &level, &context);
    if (FAILED(hr) || !swap)
    {
        // 虚拟机 / 无独显：WARP 也能拿到同一张 dxgi vtable。
        hr = create(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, nullptr, 0, D3D11_SDK_VERSION,
                    &desc, &swap, &device, &level, &context);
    }

    bool patched = false;
    if (SUCCEEDED(hr) && swap)
    {
        // 先用 QueryInterface 证明这张 swapchain 还真有 Present1 那一格，
        // 再决定 vtable 要保护/读取多少项。没有就只挂 Present。
        IDXGISwapChain1* swap1 = nullptr;
        const bool hasPresent1 =
            SUCCEEDED(swap->QueryInterface(__uuidof(IDXGISwapChain1),
                                           reinterpret_cast<void**>(&swap1))) &&
            swap1 != nullptr;
        if (swap1) swap1->Release();
        patched = PatchVtable(*reinterpret_cast<void***>(swap), hasPresent1);
    }

    if (context) context->Release();
    if (device) device->Release();
    if (swap) swap->Release();
    DestroyWindow(hwnd);

    if (!patched)
    {
        Log("渲染帧钩子：初始化失败 hr=0x%08lX", static_cast<unsigned long>(hr));
        return false;
    }

    g_active.store(true, std::memory_order_release);
    return true;
}

void FrameHookStop()
{
    if (!g_active.exchange(false, std::memory_order_acq_rel)) return;

    void** vtable = g_vtable.exchange(nullptr, std::memory_order_acq_rel);
    if (!vtable) return;

    const int slots = g_slotsProtected.load(std::memory_order_acquire);
    if (slots <= 0) return;

    DWORD oldProtect = 0;
    if (!VirtualProtect(vtable, sizeof(void*) * slots, PAGE_EXECUTE_READWRITE, &oldProtect))
        return;

    PresentFn original = g_original.load(std::memory_order_acquire);
    if (original)
        InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&vtable[kPresentSlot]),
                                   reinterpret_cast<PVOID>(original));

    Present1Fn original1 = g_original1.load(std::memory_order_acquire);
    if (original1)
        InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(&vtable[kPresent1Slot]),
                                   reinterpret_cast<PVOID>(original1));

    DWORD ignored = 0;
    VirtualProtect(vtable, sizeof(void*) * slots, oldProtect, &ignored);
    g_slotsProtected.store(0, std::memory_order_release);
    Log("渲染帧钩子：已还原 Present vtable（slots=%d）", slots);
}

bool FrameHookActive()
{
    return g_active.load(std::memory_order_acquire);
}

bool FrameHookFired()
{
    return g_logged.load(std::memory_order_acquire);
}

void FrameHookSetTick(FrameTickFn fn)
{
    g_tick.store(fn, std::memory_order_release);
}
} // namespace feel
