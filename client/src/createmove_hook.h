#pragma once

// createmove_hook.h —— 在 client.dll 的 CreateMove 里拿到 CUserCmd*，把视角增量写进去。
//
// 为什么必须在这里写：
//   - viewmodel_offset_* 只能平移视模型，做不出骨骼旋转；
//   - 写 ConVar 影响的是渲染，服务器不认；
//   - 只有 CUserCmd（每 tick 发给服务器的那份输入）里的 m_vecViewAngles 才是「真视角」。
//   CS:GO 里 view_recoil_tracking 让客户端把 aimpunch 加到 usercmd 上，我们做的是同一件事。
//
// 地址来源（不写死 RVA）：
//   1. csgo_feel.sig.ini 里由 sig-lab 生成的 createmove_sig（顺序解码 + 唯一性自检）；
//   2. 拿函数地址反查「哪个 vtable 的哪一格指向它」（hook::FindVTableSlotOf）；
//   3. 直接改那一格（.rdata 只读，用 WriteProtected），回滚就是把原指针写回去。
//   不做 inline patch：那需要指令重定位，风险远大于收益。
//
// fail-closed：签名没读到 / 扫不到唯一命中 / 找不到 vtable 槽 → 一律不装，只打日志。

#include <windows.h>
#include <cstdint>
#include <string>

#include "usercmd_probe.h"
#include "view_offset.h"

namespace feel::cm
{
struct Settings
{
    bool enabled = false;
    bool applyView = true;   // 把 view::Sum()（相机弹簧 + 后坐补偿）加到 usercmd 视角
    bool applyMove = false;  // 用预测层解出的反急停 / 空中加速覆盖 forward/side
    bool logEvery = false;   // 每次命中打一行日志（很吵，只在调参时开）
};

struct Status
{
    bool signatureFound = false;
    bool vtableFound = false;
    bool hooked = false;
    uintptr_t function = 0;
    uintptr_t vtable = 0;
    int slot = -1;
    long calls = 0;
    long detections = 0;
    long misses = 0;          // 连续零命中帧数（>0 且 calls 很大 = 参数识别失败）
    int  lastSource = -1;     // 上次命中的来源索引（0..3 寄存器，4..5 栈参数，>=6 栈拾荒）
    bool warned = false;      // 是否已经报过「零命中」告警
    std::wstring source;      // 签名来自哪个文件
    char message[192] = {};

    // 纯函数：命中来源的人类可读名（离线可测）。
    static const char* SourceName(int index);
};

// 从 directory 里的 csgo_feel.sig.ini 读 createmove_sig，装 hook。
bool Start(const std::wstring& directory, const Settings& settings);
void Stop();
bool Active();
Status Get();

// detour 里用：对候选指针做数值自证，命中后按 settings 施加。离线可测。
bool ApplyToCommand(void* buffer, size_t bytes, float refPitch, float refYaw, const Settings& settings,
                    ucmd::Layout* outLayout = nullptr);

// 已经检测出 layout 的情况下直接施加（避免 detour 里重复扫一遍）。
bool ApplyWithLayout(void* buffer, size_t bytes, const ucmd::Layout& layout, const Settings& settings,
                     char* note = nullptr, size_t noteSize = 0);

const char* Describe(const Status& status);
} // namespace feel::cm
