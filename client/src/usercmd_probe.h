#pragma once

// usercmd_probe.h —— CUserCmd 字段偏移的「数值自证」标定器（namespace feel::ucmd）。
//
// 为什么不用写死偏移：
//   CUserCmd 不是 schema 类，client.dll 里没有它的字段名表（实测：搜 "CUserCmd" 只有 6 处
//   断言字符串，搜 "ProcessMovement" 一处都没有；8 字节指针引用 0 条）。所以任何写死的
//   偏移都只是猜。这里换一条能自证的路：**用已知的视角角度反查**。
//
// 自证逻辑（Detect）：
//   我们已经能从 pawn 读到引擎的 eyeAngles（GameStateOffsets().eyeAngles）。同一 tick 里
//   CUserCmd::m_vecViewAngles 必然与它相差不到 1°（服务端还没回执时差值也极小），
//   且 roll 分量恒为 0。于是「buffer 里唯一一组 (pitch≈, yaw≈±, roll≈0) 的 float 三元组」
//   就是 viewAngles；紧跟其后的三个 float（如果都在 ±450.5 内）就是
//   forwardMove / sideMove / upMove —— 这也是 Source 系的字段顺序。
//   全部条件同时满足才算命中，否则返回 valid=false，一个字节都不写。
//
// 真正施加移动的是 usercmd（服务器只认它）：把 AirStrafeInput / CounterStrafeInput 的结果
// 写进 forwardMove / sideMove，才是「引擎层移动」；预测层无论怎么改都不改变服务器结论。

#include <cstdint>
#include <string>
#include <vector>

namespace feel::ucmd
{
struct Layout
{
    int viewAngles = -1; // 相对 cmd 起始的字节偏移
    int forwardMove = -1;
    int sideMove = -1;
    int upMove = -1;
    int score = 0;
    bool valid = false;
    std::string evidence;
};

// 角度差，处理 ±180 环绕（返回 [-180,180]）。
float AngleDelta(float a, float b);

// 纯函数：在任意内存缓冲里定位字段。refPitch/refYaw 是本 tick 从 pawn 读到的眼角。
bool Detect(const void* buffer, size_t bytes, float refPitch, float refYaw, Layout& out,
            float tolerance = 2.0f);

// 从进程内指针读一份拷贝再 Detect。
bool DetectFromPointer(uintptr_t pointer, size_t bytes, float refPitch, float refYaw, Layout& out,
                       float tolerance = 2.0f);

// 纯函数：把视角增量加进 buffer 里 viewAngles 那三个 float（pitch/yaw/roll）。
// 只做 memcpy，不改页属性 —— CUserCmd 在堆上，不需要 VirtualProtect。
// 返回 false 表示 layout 不合法或增量全 0（此时一个字节都没动）。
bool ApplyAngles(void* buffer, size_t bytes, const Layout& layout, float dPitch, float dYaw, float dRoll);

// 纯函数：把移动输入写进 forwardMove / sideMove（服务器只认这两个字段）。
bool ApplyMove(void* buffer, size_t bytes, const Layout& layout, float forward, float side);

// 把 Layout 写成 csgo_feel.usercmd.ini / 读回来。失败返回 false（含"文件不存在"）。
bool SaveLayout(const std::wstring& directory, const Layout& layout);
bool LoadLayout(const std::wstring& directory, Layout& layout);

const char* Describe(const Layout& layout);
} // namespace feel::ucmd
