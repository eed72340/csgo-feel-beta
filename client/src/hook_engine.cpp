#include "hook_engine.h"

#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#include <tlhelp32.h>

#include "log.h"

namespace feel::hook
{
namespace
{
struct SectionSpan
{
    uint8_t* start;
    size_t size;
    char name[9];
};

template <typename Fn>
void ForEachSection(const ModuleInfo& module, DWORD required, Fn fn)
{
    auto* base = reinterpret_cast<uint8_t*>(module.base);
    if (!base)
    {
        return;
    }
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    {
        return;
    }
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE)
    {
        return;
    }
    auto* section = IMAGE_FIRST_SECTION(nt);
    for (unsigned i = 0; i < nt->FileHeader.NumberOfSections; ++i, ++section)
    {
        if (required != 0 && (section->Characteristics & required) == 0)
        {
            continue;
        }
        SectionSpan span{};
        span.start = base + section->VirtualAddress;
        span.size = section->Misc.VirtualSize;
        std::memcpy(span.name, section->Name, 8);
        span.name[8] = 0;
        if (span.size != 0)
        {
            fn(span);
        }
    }
}

bool IsPadding(uint8_t value)
{
    return value == 0xCC || value == 0x90 || value == 0x00;
}

} // namespace

const char* StatusText(Status status)
{
    switch (status)
    {
    case Status::Ok: return "ok";
    case Status::NoAnchor: return "no-anchor";
    case Status::BadPattern: return "bad-pattern";
    case Status::NotReadable: return "not-readable";
    case Status::BadCallSite: return "bad-callsite";
    case Status::Occupied: return "occupied";
    case Status::Unsupported: return "unsupported";
    }
    return "unknown";
}

// ---------------------------------------------------------------- 读写

bool ReadBytes(uintptr_t address, void* out, size_t size)
{
    return SafeRead(reinterpret_cast<const void*>(address), out, size);
}

bool WriteProtected(void* address, const void* data, size_t size)
{
    if (!address || !data || size == 0)
    {
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(address, size, PAGE_EXECUTE_READWRITE, &old))
    {
        return false;
    }
    std::memcpy(address, data, size);
    FlushInstructionCache(GetCurrentProcess(), address, size);
    DWORD ignored = 0;
    VirtualProtect(address, size, old, &ignored);
    return true;
}

bool WriteData(void* address, const void* data, size_t size)
{
    if (!address || !data || size == 0)
    {
        return false;
    }
    DWORD old = 0;
    if (!VirtualProtect(address, size, PAGE_READWRITE, &old))
    {
        return false;
    }
    std::memcpy(address, data, size);
    DWORD ignored = 0;
    VirtualProtect(address, size, old, &ignored);
    return true;
}

namespace
{
// 改 5 字节 call 指令不是原子操作：如果另一个线程正好执行到这条指令，
// 可能读到「E8 + 半截 rel32」。标准做法是短暂挂起本进程其它线程，写完立即恢复。
// 只在 CallHook 安装/还原时调用，频率极低。
bool WriteCodeSuspended(void* address, const void* data, size_t size)
{
    const DWORD self = GetCurrentThreadId();
    const DWORD pid = GetCurrentProcessId();
    std::vector<HANDLE> suspended;

    HANDLE snapshot = CreateToolhelp32Snapshot(TH32CS_SNAPTHREAD, 0);
    if (snapshot != INVALID_HANDLE_VALUE)
    {
        THREADENTRY32 entry{};
        entry.dwSize = sizeof(entry);
        if (Thread32First(snapshot, &entry))
        {
            do
            {
                if (entry.th32OwnerProcessID != pid || entry.th32ThreadID == self)
                {
                    continue;
                }
                HANDLE thread = OpenThread(THREAD_SUSPEND_RESUME, FALSE, entry.th32ThreadID);
                if (!thread)
                {
                    continue;
                }
                if (SuspendThread(thread) != static_cast<DWORD>(-1))
                {
                    suspended.push_back(thread);
                }
                else
                {
                    CloseHandle(thread);
                }
            } while (Thread32Next(snapshot, &entry));
        }
        CloseHandle(snapshot);
    }

    const bool ok = WriteProtected(address, data, size);

    for (auto it = suspended.rbegin(); it != suspended.rend(); ++it)
    {
        ResumeThread(*it);
        CloseHandle(*it);
    }
    return ok;
}
} // namespace

uintptr_t ResolveRel32(uintptr_t address)
{
    int32_t disp = 0;
    if (!Read(address, disp))
    {
        return 0;
    }
    return address + 4 + static_cast<uintptr_t>(static_cast<intptr_t>(disp));
}

Range CodeRange()
{
    Range range{};
    ModuleInfo module = GetModuleInfo("client.dll");
    if (!module)
    {
        return range;
    }
    ForEachSection(module, IMAGE_SCN_MEM_EXECUTE, [&](const SectionSpan& span) {
        auto start = reinterpret_cast<uintptr_t>(span.start);
        if (range.begin == 0 || start < range.begin)
        {
            range.begin = start;
        }
        if (start + span.size > range.end)
        {
            range.end = start + span.size;
        }
    });
    return range;
}

// ---------------------------------------------------------------- 特征码

Pattern Pattern::Parse(const char* text)
{
    Pattern pattern;
    if (!text)
    {
        return pattern;
    }
    const char* cursor = text;
    while (*cursor)
    {
        while (*cursor == ' ' || *cursor == '\t' || *cursor == ',')
        {
            ++cursor;
        }
        if (!*cursor)
        {
            break;
        }
        if (*cursor == '?')
        {
            // "??" / "?" 都算通配
            ++cursor;
            if (*cursor == '?')
            {
                ++cursor;
            }
            pattern.bytes.push_back(0);
            pattern.mask.push_back(0);
            continue;
        }
        auto hex = [](char c) -> int {
            if (c >= '0' && c <= '9') return c - '0';
            if (c >= 'a' && c <= 'f') return c - 'a' + 10;
            if (c >= 'A' && c <= 'F') return c - 'A' + 10;
            return -1;
        };
        int high = hex(cursor[0]);
        int low = hex(cursor[1]);
        if (high < 0 || low < 0)
        {
            pattern.bytes.clear();
            pattern.mask.clear();
            return pattern;
        }
        pattern.bytes.push_back(static_cast<uint8_t>((high << 4) | low));
        pattern.mask.push_back(1);
        cursor += 2;
    }
    return pattern;
}

bool Pattern::MatchAt(const uint8_t* at) const
{
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        if (mask[i] && at[i] != bytes[i])
        {
            return false;
        }
    }
    return true;
}

uintptr_t Pattern::FollowRel32(uintptr_t hit, size_t offsetOfDisp)
{
    return ResolveRel32(hit + offsetOfDisp);
}

std::vector<uintptr_t> ScanAll(const ModuleInfo& module, const Pattern& pattern, size_t limit,
                               const char* sectionName)
{
    std::vector<uintptr_t> hits;
    if (!module || !pattern.Valid())
    {
        return hits;
    }
    ForEachSection(module, IMAGE_SCN_MEM_READ, [&](const SectionSpan& span) {
        if (limit != 0 && hits.size() >= limit)
        {
            return;
        }
        if (sectionName && std::strcmp(span.name, sectionName) != 0)
        {
            return;
        }
        if (span.size < pattern.Size())
        {
            return;
        }
        const size_t last = span.size - pattern.Size();
        for (size_t i = 0; i <= last; ++i)
        {
            if (pattern.MatchAt(span.start + i))
            {
                hits.push_back(reinterpret_cast<uintptr_t>(span.start + i));
                if (limit != 0 && hits.size() >= limit)
                {
                    return;
                }
            }
        }
    });
    return hits;
}

std::vector<uintptr_t> FindRipRefsToAny(const ModuleInfo& module, const uintptr_t* targets, size_t count,
                                        size_t limit)
{
    std::vector<uintptr_t> hits;
    if (!module || !targets || count == 0)
    {
        return hits;
    }
    std::vector<uintptr_t> sorted(targets, targets + count);
    std::sort(sorted.begin(), sorted.end());
    const Range code = CodeRange();
    ForEachSection(module, IMAGE_SCN_MEM_EXECUTE, [&](const SectionSpan& span) {
        if (span.size < 8)
        {
            return;
        }
        const size_t last = span.size - 4;
        for (size_t i = 0; i <= last; ++i)
        {
            if (limit != 0 && hits.size() >= limit)
            {
                return;
            }
            int32_t displacement = 0;
            std::memcpy(&displacement, span.start + i, sizeof(displacement));
            if (displacement == 0)
            {
                continue;
            }
            const uintptr_t at = reinterpret_cast<uintptr_t>(span.start + i);
            const uintptr_t target = at + 4 + static_cast<uintptr_t>(static_cast<int64_t>(displacement));
            if (!std::binary_search(sorted.begin(), sorted.end(), target))
            {
                continue;
            }
            if (code.Contains(at))
            {
                hits.push_back(at);
            }
        }
    });
    return hits;
}

uintptr_t ScanFirst(const ModuleInfo& module, const Pattern& pattern)
{
    auto hits = ScanAll(module, pattern, 1);
    return hits.empty() ? 0 : hits.front();
}

std::vector<uintptr_t> ScanCode(const ModuleInfo& module, const Pattern& pattern, size_t limit)
{
    std::vector<uintptr_t> hits;
    if (!module || !pattern.Valid())
    {
        return hits;
    }
    ForEachSection(module, IMAGE_SCN_MEM_EXECUTE, [&](const SectionSpan& span) {
        if (limit != 0 && hits.size() >= limit)
        {
            return;
        }
        if (span.size < pattern.Size())
        {
            return;
        }
        const size_t last = span.size - pattern.Size();
        for (size_t i = 0; i <= last; ++i)
        {
            if (pattern.MatchAt(span.start + i))
            {
                hits.push_back(reinterpret_cast<uintptr_t>(span.start + i));
                if (limit != 0 && hits.size() >= limit)
                {
                    return;
                }
            }
        }
    });
    return hits;
}

// ---------------------------------------------------------------- 函数识别

uintptr_t GuessFunctionStart(uintptr_t address, size_t maxBack)
{
    uintptr_t cursor = address;
    const uintptr_t floor = address > maxBack ? address - maxBack : address;
    while (cursor > floor)
    {
        uint8_t previous = 0;
        if (!Read(cursor - 1, previous))
        {
            return 0;
        }
        if (previous == 0xCC || previous == 0x90)
        {
            // 落在填充之后：如果填充是连续的，继续往前走，最后停在第一个非填充处
            uintptr_t probe = cursor - 1;
            uint8_t value = previous;
            while (probe > floor && IsPadding(value))
            {
                --probe;
                if (!Read(probe, value))
                {
                    return 0;
                }
            }
            return probe + 1;
        }
        if (previous == 0x00)
        {
            // 0x00 也可能是指令的一部分；只在出现连续 2 个 0 时当对齐填充
            uint8_t previous2 = 0;
            if (Read(cursor - 2, previous2) && previous2 == 0x00)
            {
                return cursor;
            }
        }
        --cursor;
    }
    return floor;
}

size_t FunctionSize(uintptr_t start, size_t maxScan)
{
    size_t i = 0;
    while (i + 1 < maxScan)
    {
        uint8_t a = 0;
        uint8_t b = 0;
        if (!Read(start + i, a) || !Read(start + i + 1, b))
        {
            return i;
        }
        if ((a == 0xCC && b == 0xCC) || (a == 0x90 && b == 0x90) || (a == 0x00 && b == 0x00))
        {
            return i;
        }
        ++i;
    }
    return maxScan;
}

std::vector<uintptr_t> FindCallersOf(uintptr_t target, size_t limit)
{
    std::vector<uintptr_t> callers;
    if (!target)
    {
        return callers;
    }
    ModuleInfo module = GetModuleInfo("client.dll");
    if (!module)
    {
        return callers;
    }
    ForEachSection(module, IMAGE_SCN_MEM_EXECUTE, [&](const SectionSpan& span) {
        for (size_t i = 0; i + 5 <= span.size; ++i)
        {
            if (span.start[i] != 0xE8)
            {
                continue;
            }
            auto site = reinterpret_cast<uintptr_t>(span.start + i);
            if (ResolveRel32(site + 1) == target)
            {
                callers.push_back(site);
                if (limit != 0 && callers.size() >= limit)
                {
                    return;
                }
            }
        }
    });
    return callers;
}

bool FunctionTouchesDisp32(uintptr_t functionStart, size_t functionSize, uint32_t disp32)
{
    if (!functionStart || functionSize < 8)
    {
        return false;
    }
    const uint8_t needle[4] = {
        static_cast<uint8_t>(disp32 & 0xFF),
        static_cast<uint8_t>((disp32 >> 8) & 0xFF),
        static_cast<uint8_t>((disp32 >> 16) & 0xFF),
        static_cast<uint8_t>((disp32 >> 24) & 0xFF),
    };
    uint8_t buffer[4] = {};
    for (size_t i = 0; i + 4 <= functionSize; ++i)
    {
        if (!Read(functionStart + i, buffer))
        {
            return false;
        }
        if (std::memcmp(buffer, needle, 4) == 0)
        {
            return true;
        }
    }
    return false;
}

// ---------------------------------------------------------------- vtable

int CountVTableSlots(uintptr_t vtable, int maxWalk)
{
    Range code = CodeRange();
    if (!vtable || !code.begin)
    {
        return 0;
    }
    int count = 0;
    for (int i = 0; i < maxWalk; ++i)
    {
        uintptr_t entry = 0;
        if (!Read(vtable + static_cast<uintptr_t>(i) * 8, entry))
        {
            break;
        }
        if (!code.Contains(entry))
        {
            break;
        }
        ++count;
    }
    return count;
}

VTableRef FindVTableSlotOf(uintptr_t functionAddress, int maxWalk)
{
    VTableRef result{};
    if (!functionAddress)
    {
        return result;
    }
    ModuleInfo module = GetModuleInfo("client.dll");
    if (!module)
    {
        return result;
    }
    Range code = CodeRange();

    // 只读节里找「值 == functionAddress」的 qword
    ForEachSection(module, IMAGE_SCN_MEM_READ, [&](const SectionSpan& span) {
        if (result.Valid())
        {
            return;
        }
        for (size_t i = 0; i + 8 <= span.size; i += 8)
        {
            uintptr_t value = 0;
            std::memcpy(&value, span.start + i, 8);
            if (value != functionAddress)
            {
                continue;
            }
            auto hit = reinterpret_cast<uintptr_t>(span.start + i);

            // 往回走到 vtable 头：前一格不是代码指针就停
            uintptr_t head = hit;
            for (int back = 0; back < maxWalk; ++back)
            {
                uintptr_t previous = 0;
                if (!Read(head - 8, previous))
                {
                    break;
                }
                if (!code.Contains(previous))
                {
                    break;
                }
                head -= 8;
            }

            int slot = static_cast<int>((hit - head) / 8);
            int slots = CountVTableSlots(head);
            if (slot >= 0)
            {
                result.vtable = head;
                result.slot = slot;
                result.slots = slots;
            }
            return;
        }
    });
    return result;
}

// ---------------------------------------------------------------- VMT hook

namespace
{
// CFG（Control Flow Guard）：动态生成的 stub 页默认不是合法的间接调用目标。
// 最好-effort 注册一下；系统不支持这个 API 时直接跳过。
struct CfgTargetInfo
{
    ULONG64 Offset;
    ULONG Flags;
};

constexpr ULONG kCfgCallTargetValid = 1u;

void MarkExecutableTarget(void* address, size_t size)
{
    using SetValidFn = BOOL(WINAPI*)(HANDLE, PVOID, SIZE_T, ULONG, CfgTargetInfo*);
    static SetValidFn setValid = []() -> SetValidFn {
        HMODULE kernel = GetModuleHandleW(L"kernelbase.dll");
        if (!kernel) kernel = GetModuleHandleW(L"kernel32.dll");
        if (!kernel) return nullptr;
        return reinterpret_cast<SetValidFn>(GetProcAddress(kernel, "SetProcessValidCallTargets"));
    }();
    if (!setValid || !address || !size) return;

    CfgTargetInfo info{0, kCfgCallTargetValid};
    setValid(GetCurrentProcess(), address, size, 1, &info);
}

bool SwapObjectVptr(void** object, void* value)
{
    DWORD old = 0;
    if (!VirtualProtect(object, sizeof(void*), PAGE_READWRITE, &old))
    {
        return false;
    }
    InterlockedExchangePointer(reinterpret_cast<PVOID volatile*>(object), value);
    DWORD ignored = 0;
    VirtualProtect(object, sizeof(void*), old, &ignored);
    return true;
}
} // namespace

Status VmtHook::Attach(void** object, int slot, void* detour, int copySlots)
{
    if (!object || slot < 0 || !detour)
    {
        return Status::Unsupported;
    }
    if (copySlots <= 0 || copySlots > 96)
    {
        copySlots = 96;
    }
    if (slot >= copySlots)
    {
        return Status::Unsupported;
    }

    void** current = nullptr;
    if (!Read(reinterpret_cast<uintptr_t>(object), current) || !current)
    {
        return Status::NotReadable;
    }
    // 保留原 vtable[-1] 的 RTTI 定位符：引擎 dynamic_cast / typeid 会读这一格。
    patchedRtti_ = nullptr;
    void* rtti = nullptr;
    if (Read(reinterpret_cast<uintptr_t>(current) - sizeof(void*), rtti))
    {
        patchedRtti_ = rtti;
    }

    for (int i = 0; i < copySlots; ++i)
    {
        void* entry = nullptr;
        if (!Read(reinterpret_cast<uintptr_t>(current) + static_cast<uintptr_t>(i) * sizeof(void*), entry))
        {
            copySlots = i;
            break;
        }
        originalVtable_[i] = entry;
        patchedVtable_[i] = entry;
    }
    if (copySlots <= slot)
    {
        return Status::Unsupported;
    }

    void* original = originalVtable_[slot];
    if (original == detour)
    {
        return Status::Occupied;
    }

    patchedVtable_[slot] = detour;
    object_ = object;
    baseVtable_ = current;
    slot_ = slot;
    slots_ = copySlots;

    if (!SwapObjectVptr(object, patchedVtable_))
    {
        object_ = nullptr;
        baseVtable_ = nullptr;
        slot_ = -1;
        slots_ = 0;
        return Status::NotReadable;
    }

    NoteHookInstalled(true);
    Log("[hook] vmt slot %d hooked (%p -> %p)", slot, original, detour);
    return Status::Ok;
}

void* VmtHook::Original(int slot) const
{
    if (slot < 0 || slot >= slots_)
    {
        return nullptr;
    }
    return originalVtable_[slot];
}

void VmtHook::Restore()
{
    if (!object_)
    {
        return;
    }
    // 只有对象 vptr 仍指向我们的副本时才写回。对象已销毁 / 被复用的情况下
    // 宁可放弃还原，也不要把别的堆内存改坏。
    void* current = nullptr;
    if (Read(reinterpret_cast<uintptr_t>(object_), current) && current == patchedVtable_)
    {
        SwapObjectVptr(object_, baseVtable_);
    }
    object_ = nullptr;
    baseVtable_ = nullptr;
    slot_ = -1;
    slots_ = 0;
    NoteHookInstalled(false);
}

// ---------------------------------------------------------------- VmtTable

Status VmtTable::Attach(void** object, int maxSlots)
{
    if (!object || maxSlots <= 0)
    {
        return Status::Unsupported;
    }
    if (maxSlots > 96)
    {
        maxSlots = 96;
    }
    Restore();

    void** current = nullptr;
    if (!Read(reinterpret_cast<uintptr_t>(object), current) || !current)
    {
        return Status::NotReadable;
    }
    patchedRtti_ = nullptr;
    void* rtti = nullptr;
    if (Read(reinterpret_cast<uintptr_t>(current) - sizeof(void*), rtti))
    {
        patchedRtti_ = rtti;
    }

    int copied = 0;
    for (; copied < maxSlots; ++copied)
    {
        void* entry = nullptr;
        if (!Read(reinterpret_cast<uintptr_t>(current) + static_cast<uintptr_t>(copied) * sizeof(void*), entry))
        {
            break;
        }
        originalVtable_[copied] = entry;
        patchedVtable_[copied] = entry;
    }
    if (copied == 0)
    {
        return Status::NotReadable;
    }

    slots_ = copied;
    object_ = object;
    // 还原时写回对象原来的 vptr，而不是我们副本里的表项。
    baseVtable_ = current;

    if (!SwapObjectVptr(object, patchedVtable_))
    {
        object_ = nullptr;
        baseVtable_ = nullptr;
        slots_ = 0;
        return Status::NotReadable;
    }
    return Status::Ok;
}

bool VmtTable::SetSlot(int slot, void* fn)
{
    if (!object_ || slot < 0 || slot >= slots_ || !fn)
    {
        return false;
    }
    patchedVtable_[slot] = fn;
    return true;
}

void* VmtTable::Original(int slot) const
{
    if (slot < 0 || slot >= slots_)
    {
        return nullptr;
    }
    return originalVtable_[slot];
}

void VmtTable::Restore()
{
    if (!object_)
    {
        return;
    }
    void* current = nullptr;
    if (Read(reinterpret_cast<uintptr_t>(object_), current) && current == patchedVtable_)
    {
        SwapObjectVptr(object_, baseVtable_);
    }
    object_ = nullptr;
    baseVtable_ = nullptr;
    slots_ = 0;
}

// ---------------------------------------------------------------- call-site hook

Status CallHook::Attach(uintptr_t callSite, void* detour)
{
    if (!callSite || !detour)
    {
        return Status::Unsupported;
    }
    uint8_t opcode = 0;
    if (!Read(callSite, opcode))
    {
        return Status::NotReadable;
    }
    if (opcode != 0xE8)
    {
        return Status::BadCallSite;
    }
    uintptr_t target = ResolveRel32(callSite + 1);
    if (!target)
    {
        return Status::NotReadable;
    }
    if (!ReadBytes(callSite, saved_, 5))
    {
        return Status::NotReadable;
    }

    int64_t delta = static_cast<int64_t>(reinterpret_cast<uintptr_t>(detour)) -
                    static_cast<int64_t>(callSite + 5);
    if (delta > INT32_MAX || delta < INT32_MIN)
    {
        return Status::Unsupported;
    }

    uint8_t patch[5] = {0xE8};
    int32_t rel = static_cast<int32_t>(delta);
    std::memcpy(patch + 1, &rel, 4);
    if (!WriteCodeSuspended(reinterpret_cast<void*>(callSite), patch, sizeof(patch)))
    {
        return Status::NotReadable;
    }

    site_ = callSite;
    target_ = target;
    NoteHookInstalled(true);
    Log("[hook] call-site %p -> %p (was %p)", reinterpret_cast<void*>(callSite), detour,
        reinterpret_cast<void*>(target));
    return Status::Ok;
}

void CallHook::Restore()
{
    if (!site_)
    {
        return;
    }
    WriteCodeSuspended(reinterpret_cast<void*>(site_), saved_, sizeof(saved_));
    site_ = 0;
    target_ = 0;
    NoteHookInstalled(false);
}

// ---------------------------------------------------------------- ABI stub

void MarkCallTarget(void* address, size_t size)
{
    MarkExecutableTarget(address, size);
}

void* BuildCallThenCallbackStub(void* original, StubCallback callback, int id, size_t* outSize)
{
    if (!original || !callback)
    {
        return nullptr;
    }

    // 机器码布局（Win64）：
    //   push rsi / push rdi              保存两个 callee-saved 寄存器（rep movsq 用）
    //   sub rsp, 0x138                   给局部/返回值留空间；此时 rsp 16 字节对齐
    //   mov [rsp+0xE0], rcx              保存第一个参数寄存器（rep movsq 会用它）
    //   lea rsi,[rsp+0x170] / lea rdi,[rsp+0x20] / mov ecx,16 / rep movsq
    //                                    把调用者的栈参数（第 5 个起）复制到新栈帧
    //   mov rcx,[rsp+0xE0]               恢复第一个参数
    //   mov r11,original / call r11      原样调用原函数（参数寄存器未动）
    //   mov [rsp+0x100],rax / [rsp+0x108],rdx / xmm0 / xmm1
    //                                    保存整数/SSE 返回值
    //   mov ecx,id / mov r11,callback / call r11
    //   mov rax,[rsp+0x100] ... 恢复返回值
    //   add rsp,0x138 / pop rdi / pop rsi / ret
    //
    // 关键点：原函数是在 rsp 仍对齐、且第 5+ 个栈参数已复制到新位置之后才调用的，
    // 所以不会破坏 CreateMove / 动画更新这类带栈参数的函数。
    constexpr size_t kFrame = 0x138;
    constexpr size_t kStackArgs = 16 * sizeof(uint64_t);
    constexpr size_t kCodeSize = 128;
    auto* code = static_cast<uint8_t*>(
        VirtualAlloc(nullptr, kCodeSize, MEM_COMMIT | MEM_RESERVE, PAGE_EXECUTE_READWRITE));
    if (!code)
    {
        return nullptr;
    }

    size_t at = 0;
    auto emit = [&](uint8_t byte) { code[at++] = byte; };
    auto emit32 = [&](uint32_t value) { std::memcpy(code + at, &value, 4); at += 4; };
    auto emit64 = [&](uintptr_t value) { std::memcpy(code + at, &value, 8); at += 8; };

    emit(0x56);                                  // push rsi
    emit(0x57);                                  // push rdi
    emit(0x48); emit(0x81); emit(0xEC); emit32(static_cast<uint32_t>(kFrame)); // sub rsp, frame

    // mov [rsp+0xE0], rcx
    emit(0x48); emit(0x89); emit(0x8C); emit(0x24); emit32(0xE0);

    // lea rsi, [rsp + kFrame + 16 + 0x28]   ; 调用者栈参数起点
    emit(0x48); emit(0x8D); emit(0xB4); emit(0x24);
    emit32(static_cast<uint32_t>(kFrame + 16 + 0x28));
    // lea rdi, [rsp + 0x20]                 ; 原函数看到的第 5 个参数
    emit(0x48); emit(0x8D); emit(0xBC); emit(0x24); emit32(0x20);
    // mov ecx, 16
    emit(0xB9); emit32(static_cast<uint32_t>(kStackArgs / sizeof(uint64_t)));
    // rep movsq
    emit(0xF3); emit(0x48); emit(0xA5);

    // mov rcx, [rsp+0xE0]
    emit(0x48); emit(0x8B); emit(0x8C); emit(0x24); emit32(0xE0);

    // mov r11, original; call r11
    // 用 r11 而不是 rax：rax/al 在可变参数调用里承载「SSE 参数个数」，
    // 不能在转发前被踩掉。
    emit(0x49); emit(0xBB); emit64(reinterpret_cast<uintptr_t>(original));
    emit(0x41); emit(0xFF); emit(0xD3);

    // mov [rsp+0x100], rax
    emit(0x48); emit(0x89); emit(0x84); emit(0x24); emit32(0x100);
    // mov [rsp+0x108], rdx
    emit(0x48); emit(0x89); emit(0x94); emit(0x24); emit32(0x108);
    // movups [rsp+0x110], xmm0
    emit(0x0F); emit(0x11); emit(0x84); emit(0x24); emit32(0x110);
    // movups [rsp+0x120], xmm1
    emit(0x0F); emit(0x11); emit(0x8C); emit(0x24); emit32(0x120);

    // mov ecx, id
    emit(0xB9); emit32(static_cast<uint32_t>(id));
    // mov r11, callback; call r11
    emit(0x49); emit(0xBB); emit64(reinterpret_cast<uintptr_t>(callback));
    emit(0x41); emit(0xFF); emit(0xD3);

    // 恢复返回值
    emit(0x48); emit(0x8B); emit(0x84); emit(0x24); emit32(0x100);
    emit(0x48); emit(0x8B); emit(0x94); emit(0x24); emit32(0x108);
    emit(0x0F); emit(0x10); emit(0x84); emit(0x24); emit32(0x110);
    emit(0x0F); emit(0x10); emit(0x8C); emit(0x24); emit32(0x120);

    // add rsp, frame; pop rdi; pop rsi; ret
    emit(0x48); emit(0x81); emit(0xC4); emit32(static_cast<uint32_t>(kFrame));
    emit(0x5F);
    emit(0x5E);
    emit(0xC3);

    FlushInstructionCache(GetCurrentProcess(), code, at);
    MarkExecutableTarget(code, at);
    if (outSize)
    {
        *outSize = at;
    }
    return code;
}

void FreeExecutableStub(void* stub)
{
    if (stub)
    {
        VirtualFree(stub, 0, MEM_RELEASE);
    }
}

// ---------------------------------------------------------------- 计数

namespace
{
std::atomic<int> g_installed{0};
}

void NoteHookInstalled(bool installed)
{
    if (installed)
    {
        g_installed.fetch_add(1, std::memory_order_relaxed);
    }
    else
    {
        int current = g_installed.load(std::memory_order_relaxed);
        while (current > 0 && !g_installed.compare_exchange_weak(current, current - 1,
                                                                  std::memory_order_relaxed))
        {
        }
    }
}

int InstalledHookCount()
{
    return g_installed.load(std::memory_order_relaxed);
}

} // namespace feel::hook
