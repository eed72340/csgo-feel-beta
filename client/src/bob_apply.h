#pragma once

namespace feel
{
struct BobApplySettings
{
    bool enabled = true;
    bool bob = true;

    // bob 的「设计像素」到 viewmodel_offset 单位的换算（可调）
    float xScale = 0.020f;
    float yScale = 0.020f;

    // 切枪动画：换枪时枪模先下沉再回弹。
    // 本地触发源是「当前武器 handle 变化」，和客户端预测的换枪同一帧。
    bool qieqiang = true;
    float qieqiangAmount = 0.55f; // 下沉幅度（viewmodel_offset 单位）
    float qieqiangTime = 0.35f;   // 整个动画时长（秒），首尾都回到原位

    // 枪口上扬：每发真实开火（弹匣下降）给枪模一次向上冲量，再按弹簧回正。
    bool recoil = true;
    float recoilKick = 0.30f;
    // 真实后坐角 -> offset 的增益（服务端遥测给出 punchPitch 时使用）。
    float punchGain = 0.35f;

    // 允许在未验证的 client.dll build 上继续读本地状态。
    // 默认 0 = fail-closed；只有确认过偏移的用户才应显式打开。
    bool allowUnverifiedBuild = false;

    // 启动时跑内存诊断（字符串 -> 指针反查、ConVar 对象 dump）。
    // 这是开发期定位用的重活，默认关闭。
    bool diagnostics = false;

    // 用 IDXGISwapChain::Present 作为渲染帧同步点：工作线程只算值，
    // 真正的 offset 写入放在渲染线程，避免和引擎同帧动画更新竞争。
    // 钩子失败（Vulkan / 无 D3D11）时自动退回 2ms 工作线程直接写。
    bool renderHook = true;

    int toggleKey = 0x77; // F8：急停 / 恢复
};

// 启动后台线程：按帧读写 viewmodel_offset_x/y/z，让枪模按 CS:GO 的规律晃动。
bool BobApplyStart();
void BobApplyStop();
void BobApplyRestore();

// ini 里写了 diagnostics=1 才为 true（只在 BobApplyStart 读配置之后有效）。
bool BobApplyDiagnostics();
}
