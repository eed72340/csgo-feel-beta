#pragma once

// hook_engine.h —— 引擎级 hook 的基础设施。
//
// 设计原则（与仓库现有代码一致，只是补上缺的三块能力）：
//   1. 不写死 RVA。CS2 每次更新都会挪地址，写死的 RVA 只能换一次 DLL 崩溃。
//      这里所有地址都走「特征码 -> 交叉引用 -> 调用链上行 -> 行为校验」。
//   2. 只做三种改动，都可完整回滚：
//        - VmtHook    ：复制 vtable，换掉一个槽，再换对象的 vptr（虚拟函数）
//        - CallHook   ：只改一条 5 字节 E8 rel32 调用点（不需要反汇编器）
//        - WriteProtected：受控字节写（opcode 级 patch，带 VEH 可选）
//   3. 找不到锚点就 fail-closed：记日志，不猜偏移，不跑野指针。

#include <windows.h>
#include <cstdint>
#include <cstddef>
#include <string>
#include <vector>

#include "mem.h"

namespace feel::hook
{
enum class Status
{
    Ok = 0,
    NoAnchor,      // 特征码 / 交叉引用没找到
    BadPattern,    // 特征码语法错误
    NotReadable,   // 目标页不可读，或读到的内容不合理
    BadCallSite,   // 目标位置不是 E8 rel32
    Occupied,      // 已被别人 patch（不是原始字节）
    Unsupported,   // 平台 / 布局不支持
};

const char* StatusText(Status status);

// ---------------------------------------------------------------- 读写

bool ReadBytes(uintptr_t address, void* out, size_t size);

template <typename T>
bool Read(uintptr_t address, T& out)
{
    return ReadBytes(address, &out, sizeof(T));
}

// VirtualProtect 改页属性后 memcpy，再把属性改回去。
// 只用于代码 / 只读数据段的一次性 patch。
bool WriteProtected(void* address, const void* data, size_t size);

// 数据写（非代码）：PAGE_READWRITE，不刷指令缓存。
// 骨骼数组每帧都要写，用 PAGE_EXECUTE_READWRITE + FlushInstructionCache 太贵。
bool WriteData(void* address, const void* data, size_t size);

// address 指向一个 RIP 相对 disp32，返回 disp32 + 4 + disp。
uintptr_t ResolveRel32(uintptr_t address);

// 代码段范围（用于判断「这个 qword 是不是函数指针」）。
struct Range
{
    uintptr_t begin = 0;
    uintptr_t end = 0;

    bool Contains(uintptr_t value) const { return value >= begin && value < end; }
};

Range CodeRange();

// ---------------------------------------------------------------- 特征码

struct Pattern
{
    std::vector<uint8_t> bytes;
    std::vector<uint8_t> mask; // 1 = 必须相等，0 = 通配

    static Pattern Parse(const char* text);
    bool Valid() const { return !bytes.empty(); }
    size_t Size() const { return bytes.size(); }
    bool MatchAt(const uint8_t* at) const;

    // 命中后往前 numBytes 读取 disp32，返回解析出的绝对地址（0 = 读不到）。
    static uintptr_t FollowRel32(uintptr_t hit, size_t offsetOfDisp);
};

// 在所有可读节里扫（代码段 + rdata 都能扫，特征码里带 ?? 的部分允许落在任何位置）。
// limit = 0 表示不限；sectionName 非空时只扫名字匹配的节。
std::vector<uintptr_t> ScanAll(const ModuleInfo& module, const Pattern& pattern,
                               size_t limit = 0, const char* sectionName = nullptr);
uintptr_t ScanFirst(const ModuleInfo& module, const Pattern& pattern);

// 只在代码段扫（更快，用于函数体扫描）。
std::vector<uintptr_t> ScanCode(const ModuleInfo& module, const Pattern& pattern, size_t limit = 0);

// 按「数据锚点」找代码：把代码段每个位置当成 RIP 相对 disp32，算出它指向的地址，
// 命中 targets 之一就记下这个引用点（disp32 所在地址）。
// 为什么需要它：ConVar 对象 / ConVarRef 全局这类锚点在 .data 里，函数体内只有
// [rip+disp32] 形式（不是 8 字节绝对指针），FindPointersTo 扫不到。
std::vector<uintptr_t> FindRipRefsToAny(const ModuleInfo& module, const uintptr_t* targets, size_t count,
                                        size_t limit = 4096);

// ---------------------------------------------------------------- 函数识别

// 从 addr 往回找函数起点（启发式）：跳过 0xCC / 0x90 / 0x00 填充，取填充后第一个字节。
// 找不到就返回 0。调用方必须再用行为校验确认（见 hook_targets.cpp）。
uintptr_t GuessFunctionStart(uintptr_t addr, size_t maxBack = 0x1000);

// 从函数起点往后找 0xCC 填充或 ret+填充，返回函数体大小（上限 maxScan）。
size_t FunctionSize(uintptr_t start, size_t maxScan = 0x2000);

// 扫代码段里所有 E8 rel32，返回真正 call 到 target 的调用点（call 指令本身的地址）。
std::vector<uintptr_t> FindCallersOf(uintptr_t target, size_t limit = 0);

// 函数体内是否出现了 disp32 形式的成员访问（例如 [reg+0x3588] 编码成 88 35 00 00）。
// 这是「这个函数读过某个字段」的廉价证据，比特征码稳。
bool FunctionTouchesDisp32(uintptr_t functionStart, size_t functionSize, uint32_t disp32);

// ---------------------------------------------------------------- vtable

struct VTableRef
{
    uintptr_t vtable = 0;
    int slot = -1;
    int slots = 0;

    bool Valid() const { return vtable != 0 && slot >= 0; }
};

// 在只读节里找「哪个 vtable 的哪一格指向 fnAddr」。
// 回溯规则：往前走到前一格不是代码指针为止（MSVC vtable 前面是 RTTI 定位符，落在 rdata，不是 .text）。
VTableRef FindVTableSlotOf(uintptr_t functionAddress, int maxWalk = 64);
int CountVTableSlots(uintptr_t vtable, int maxWalk = 512);

// ---------------------------------------------------------------- VMT hook

// 只换一个槽：复制整张 vtable（最多 slots），替换 slot，然后把对象 vptr 指向副本。
//
// 注意：同一个对象上装多个 VmtHook 时每个都从「当前 vptr」复制，还原必须按
// **安装逆序**进行，否则对象 vptr 会停在某个中间副本上（副本里的其它槽可能指向
// 已释放的 detour）。需要一次改多个槽时优先用下面的 VmtTable。
class VmtHook
{
public:
    VmtHook() = default;
    VmtHook(const VmtHook&) = delete;
    VmtHook& operator=(const VmtHook&) = delete;
    ~VmtHook() { Restore(); }

    Status Attach(void** object, int slot, void* detour, int copySlots = 96);
    void* Original(int slot) const;
    void Restore();

    bool Active() const { return object_ != nullptr; }
    int Slot() const { return slot_; }
    void* Detour() const { return slot_ >= 0 ? patchedVtable_[slot_] : nullptr; }

private:
    void** object_ = nullptr;
    void** baseVtable_ = nullptr; // 对象原来的 vptr（还原时写回它，而不是写回副本）
    void* originalVtable_[96] = {};
    // 必须紧挨在 patchedVtable_ 前面：对象 vptr 指向 patchedVtable_ 后，
    // 引擎读 vtable[-1]（MSVC RTTI CompleteObjectLocator）会读到这一格。
    void* patchedRtti_ = nullptr;
    void* patchedVtable_[96] = {};
    int slot_ = -1;
    int slots_ = 0;
};

// 一次复制整张 vtable、可以同时改多个槽，最后只还原一次。
// 探针（几十个槽）和常驻写入点都走这个，避免 VmtHook 链式复制的还原顺序问题。
class VmtTable
{
public:
    VmtTable() = default;
    VmtTable(const VmtTable&) = delete;
    VmtTable& operator=(const VmtTable&) = delete;
    ~VmtTable() { Restore(); }

    // 复制 object 当前 vptr 指向的 vtable（最多 maxSlots 项），并把 object 的
    // vptr 换成我们的副本。slots_ 是实际复制成功的项数。
    Status Attach(void** object, int maxSlots = 96);

    bool SetSlot(int slot, void* fn);
    void* Original(int slot) const;

    // 只在「对象 vptr 仍然指向我们的副本」时才写回，避免对象已销毁后改到
    // 被复用的堆内存。
    void Restore();

    bool Active() const { return object_ != nullptr; }
    int Slots() const { return slots_; }

private:
    void** object_ = nullptr;
    void** baseVtable_ = nullptr;
    void* originalVtable_[96] = {};
    // 同 VmtHook：patchedVtable_[-1] 必须是原 vtable 的 RTTI 定位符。
    void* patchedRtti_ = nullptr;
    void* patchedVtable_[96] = {};
    int slots_ = 0;
};

// ---------------------------------------------------------------- ABI stub

// 生成一段 x64 机器码：
//   1. 用原样参数寄存器调用 original；
//   2. 保存整数/SSE 返回值；
//   3. 以 ecx=id 调用 callback（普通 C 函数）；
//   4. 恢复返回值并 ret。
// 不假设参数个数 / 浮点参数位置，也不改任何参数寄存器，所以可以挂在任意
// 「每帧一次」的虚函数槽上转发。返回的代码页调用方负责 FreeExecutableStub。
using StubCallback = void (*)(int id);
void* BuildCallThenCallbackStub(void* original, StubCallback callback, int id, size_t* outSize = nullptr);
void FreeExecutableStub(void* stub);

// 把一段动态代码登记为 CFG 合法间接调用目标（系统不支持时静默跳过）。
void MarkCallTarget(void* address, size_t size);

// ---------------------------------------------------------------- call-site hook

// 只改一条 E8 rel32：把该次调用重定向到 detour。
// 优点：不需要反汇编器，不需要搬指令，回滚只需写回 5 字节。
// 缺点：只影响这一个调用点（对「只想改某一处语义」反而是优点）。
class CallHook
{
public:
    CallHook() = default;
    CallHook(const CallHook&) = delete;
    CallHook& operator=(const CallHook&) = delete;
    ~CallHook() { Restore(); }

    Status Attach(uintptr_t callSite, void* detour);
    void Restore();

    bool Active() const { return site_ != 0; }
    uintptr_t OriginalTarget() const { return target_; }

    template <typename Fn, typename... Args>
    auto CallOriginal(Args... args) const
    {
        return reinterpret_cast<Fn>(target_)(args...);
    }

private:
    uintptr_t site_ = 0;
    uintptr_t target_ = 0;
    uint8_t saved_[5] = {};
};

// ---------------------------------------------------------------- 全部回滚

// 按安装逆序回收所有 hook（由各模块自己管理；这里只提供计数与日志）。
void NoteHookInstalled(bool installed);
int  InstalledHookCount();

} // namespace feel::hook
