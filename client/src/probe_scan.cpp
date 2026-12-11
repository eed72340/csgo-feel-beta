#include "probe_scan.h"

#include "log.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <cstring>

namespace feel::probe
{
namespace
{
constexpr uintptr_t kMinUserPointer = 0x10000;
// 规范用户态地址上限（x64 用户空间 47 位）
constexpr uintptr_t kMaxUserPointer = 0x7FFFFFFFFFFFULL;

bool ReadPtr(uintptr_t at, uintptr_t& value) { return hook::ReadBytes(at, &value, sizeof(value)); }
} // namespace

bool LooksLikePointer(uintptr_t value)
{
    if (value < kMinUserPointer || value > kMaxUserPointer) return false;
    if (value & 0x7) return false; // 对象至少 8 字节对齐
    return true;
}

bool VtableInModule(uintptr_t vtable, const ModuleInfo& module)
{
    if (!LooksLikePointer(vtable)) return false;
    const uintptr_t begin = module.base;
    const uintptr_t end = module.base + module.size;
    return vtable >= begin && vtable < end;
}

void FindObjects(uintptr_t base, size_t bytes, const ModuleInfo& module, std::vector<Object>& out,
                 size_t maxOut)
{
    out.clear();
    if (!base || bytes < 8) return;
    std::vector<uint8_t> buffer(bytes);
    if (!hook::ReadBytes(base, buffer.data(), bytes)) return;

    for (size_t i = 0; i + 8 <= bytes; i += 8)
    {
        uintptr_t value = 0;
        std::memcpy(&value, buffer.data() + i, 8);
        if (!LooksLikePointer(value)) continue;
        uintptr_t vtable = 0;
        if (!ReadPtr(value, vtable)) continue;
        if (!VtableInModule(vtable, module)) continue;
        out.push_back(Object{value, vtable, 1});
        if (out.size() >= maxOut) return;
    }
}

void SearchSkeleton(const std::vector<uintptr_t>& roots, const ModuleInfo& module,
                    std::vector<SkeletonHit>& out, size_t maxOut)
{
    out.clear();
    if (roots.empty()) return;

    std::vector<uintptr_t> owners;
    for (uintptr_t root : roots)
    {
        if (!root) continue;
        owners.push_back(root);
        std::vector<Object> objects;
        FindObjects(root, 0x800, module, objects, 12);
        for (const auto& object : objects) owners.push_back(object.address);
    }

    for (uintptr_t owner : owners)
    {
        // 情况 1：对象本身就是骨骼数组
        bone::Skeleton direct = bone::Detect(owner);
        if (direct.Valid())
        {
            out.push_back(SkeletonHit{owner, owner, 0, 1, direct});
            if (out.size() >= maxOut) return;
            continue;
        }

        // 情况 2：骨骼数组指针是它的某个字段
        std::vector<uint8_t> buffer(0x600);
        if (!hook::ReadBytes(owner, buffer.data(), buffer.size())) continue;
        for (size_t i = 0; i + 8 <= buffer.size(); i += 8)
        {
            uintptr_t value = 0;
            std::memcpy(&value, buffer.data() + i, 8);
            if (!LooksLikePointer(value)) continue;
            bone::Skeleton skeleton = bone::Detect(value);
            if (!skeleton.Valid()) continue;
            out.push_back(SkeletonHit{owner, value, static_cast<int>(i), 2, skeleton});
            if (out.size() >= maxOut) return;
        }
    }
}

int PickPerFrameSlot(const std::vector<bone::SlotProbe>& probes, int frames)
{
    if (frames <= 0) return -1;
    const double low = static_cast<double>(frames) * 0.8;
    const double high = static_cast<double>(frames) * 1.2;
    int best = -1;
    double bestError = 1e18;
    for (const auto& probe : probes)
    {
        const double calls = static_cast<double>(probe.calls);
        if (calls < low || calls > high) continue;
        const double error = std::fabs(calls - static_cast<double>(frames));
        if (error < bestError)
        {
            bestError = error;
            best = probe.slot;
        }
    }
    return best;
}

bool SaveSlot(const std::wstring& directory, int slot)
{
    if (directory.empty() || slot < 0) return false;
    const std::wstring path = directory + L"\\csgo_feel.slots.ini";
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") || !file) return false;
    std::fprintf(file, "# 由 ProbeSlots 自动标定，可删。anim_slot = -1 表示未确认\n");
    std::fprintf(file, "anim_slot = %d\n", slot);
    std::fclose(file);
    return true;
}

int LoadSlot(const std::wstring& directory)
{
    if (directory.empty()) return -1;
    const std::wstring path = directory + L"\\csgo_feel.slots.ini";
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"rb") || !file) return -1;
    int slot = -1;
    char line[256]{};
    while (std::fgets(line, sizeof(line), file))
    {
        int value = -1;
        if (sscanf_s(line, " anim_slot = %d", &value) == 1) slot = value;
    }
    std::fclose(file);
    return slot;
}

} // namespace feel::probe
