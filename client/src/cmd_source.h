#pragma once

// cmd_source.h —— CreateMove detour 里「哪个参数才是 CUserCmd」的候选收集（namespace feel::cm）。
//
// 上一版的缺陷：只拿 a1/a2/a3 三个寄存器参数做自证，都不中就当帧放行且只把
// detections 停在 0 —— 属于「静默不施加」，现场根本看不出为什么没生效。
//
// 这一版改成「广度搜索 + 缓存 + 大声报警」：
//   1. 候选来源扩到 6 个寄存器/栈参数；
//   2. 再对 CreateMove 的栈帧做指针拾荒（CUserCmd* 常常是函数里的局部变量，
//      Detour 的 a1..a4 里根本没有它）；
//   3. 命中的来源记下来，下一帧先试它（快路径）；
//   4. 连续 N 帧零命中就打印一条带参数的诊断，并在 Status 里置 warning。

#include <cstdint>

namespace feel::cm
{
struct Source
{
    uintptr_t pointer = 0;
    int index = -1;      // 0..3 = 寄存器参数，4..5 = 栈参数，>=6 = 栈拾荒
    const char* name = ""; // "rcx" / "rdx" / "r8" / "r9" / "arg5" / "arg6" / "stack+N"
};

// 纯函数：从原始候选里筛出「可能是指针」的那些。
// 规则：非 0、不在 [selfBegin,selfEnd)（自己的 DLL）、不在 [codeBegin,codeEnd)（代码段）、去重。
int CollectSources(const uintptr_t* values, int count, uintptr_t selfBegin, uintptr_t selfEnd,
                   uintptr_t codeBegin, uintptr_t codeEnd, Source* out, int maxOut);

// 纯函数：栈拾荒。把 [words, words+count) 里「看着像堆指针」的字挑出来。
// 判据：非 0、8 对齐、不在代码段、不在自身模块、不在栈自身范围内。
int ScavengeStack(const uintptr_t* words, int count, uintptr_t selfBegin, uintptr_t selfEnd,
                  uintptr_t codeBegin, uintptr_t codeEnd, uintptr_t stackBegin, uintptr_t stackEnd,
                  Source* out, int maxOut, int startIndex);
} // namespace feel::cm
