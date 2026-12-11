#include "cmd_source.h"

namespace feel::cm
{
namespace
{
bool Inside(uintptr_t value, uintptr_t begin, uintptr_t end)
{
    return begin != 0 && end > begin && value >= begin && value < end;
}

bool AlreadyThere(const Source* out, int count, uintptr_t value)
{
    for (int i = 0; i < count; ++i)
    {
        if (out[i].pointer == value) return true;
    }
    return false;
}
} // namespace

int CollectSources(const uintptr_t* values, int count, uintptr_t selfBegin, uintptr_t selfEnd,
                   uintptr_t codeBegin, uintptr_t codeEnd, Source* out, int maxOut)
{
    static const char* kNames[6] = {"rcx", "rdx", "r8", "r9", "arg5", "arg6"};
    int written = 0;
    if (!values || !out || maxOut <= 0) return 0;
    for (int i = 0; i < count && written < maxOut; ++i)
    {
        const uintptr_t value = values[i];
        if (!value) continue;
        if (Inside(value, selfBegin, selfEnd)) continue;   // 别把跳板/自己当缓冲区
        if (Inside(value, codeBegin, codeEnd)) continue;   // 代码地址不是数据
        if (AlreadyThere(out, written, value)) continue;
        out[written].pointer = value;
        out[written].index = i;
        out[written].name = i < 6 ? kNames[i] : "arg";
        ++written;
    }
    return written;
}

int ScavengeStack(const uintptr_t* words, int count, uintptr_t selfBegin, uintptr_t selfEnd,
                  uintptr_t codeBegin, uintptr_t codeEnd, uintptr_t stackBegin, uintptr_t stackEnd,
                  Source* out, int maxOut, int startIndex)
{
    int written = 0;
    if (!words || !out || maxOut <= 0) return 0;
    for (int i = 0; i < count && written < maxOut; ++i)
    {
        const uintptr_t value = words[i];
        if (!value) continue;
        if (value & 7) continue;                            // 堆上的结构体基本 8 对齐
        if (Inside(value, selfBegin, selfEnd)) continue;
        if (Inside(value, codeBegin, codeEnd)) continue;
        if (Inside(value, stackBegin, stackEnd)) continue;  // 栈指针本身没用
        if (AlreadyThere(out, written, value)) continue;
        out[written].pointer = value;
        out[written].index = startIndex + i;
        out[written].name = "stack-scan";
        ++written;
    }
    return written;
}
} // namespace feel::cm
