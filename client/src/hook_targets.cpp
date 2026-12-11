#include "hook_targets.h"

#include <cstdio>
#include <cstring>
#include <algorithm>

#include "game_state.h"
#include "hook_engine.h"
#include "log.h"

namespace feel::hook
{
namespace
{
struct FieldName
{
    uint32_t offset;
    const char* name;
};

// 字段偏移必须用当前 build 实际生效的值（schema 解析的结果），
// 否则「哪个函数访问过 [reg+offset]」这条锚点会全盘错位。
std::vector<FieldName> Fields()
{
    const auto& o = GameStateOffsets();
    return {
        { o.lifeState, "lifeState" },
        { o.flags, "flags" },
        { o.velocity, "velocity" },
        { o.eyeAngles, "eyeAngles" },
        { o.weaponServices, "weaponServices" },
        { o.activeWeapon, "activeWeapon" },
        { o.ItemDefIndex(), "itemDefIndex" },
        { o.clip, "clip" },
        { o.inReload, "inReload" },
    };
}

int CountFieldHits(uintptr_t function, size_t size, uint32_t offset)
{
    int hits = 0;
    for (size_t i = 1; i + 4 <= size; ++i)
    {
        uint32_t value = 0;
        if (!ReadBytes(function + i, &value, 4))
        {
            break;
        }
        if (value != offset)
        {
            continue;
        }
        uint8_t modrm = 0;
        if (!ReadBytes(function + i - 1, &modrm, 1))
        {
            continue;
        }
        if ((modrm & 0xC0) == 0x80)
        {
            ++hits;
        }
    }
    return hits;
}

} // namespace

const char* PawnOffsetName(uint32_t offset)
{
    for (const auto& field : Fields())
    {
        if (field.offset == offset)
        {
            return field.name;
        }
    }
    return "?";
}

std::string Candidate::Describe() const
{
    char buffer[256];
    std::snprintf(buffer, sizeof(buffer), "fn=0x%llX size=%zu hits=%d distinct=%d [%s] score=%d",
                  static_cast<unsigned long long>(function), size, hits, distinct, touched.c_str(),
                  Score());
    return std::string(buffer);
}

std::vector<Candidate> FindByOffset(uint32_t offset, size_t maxCandidates)
{
    std::vector<Candidate> results;
    ModuleInfo module = GetModuleInfo("client.dll");
    if (!module || !module.size)
    {
        Log("[targets] client.dll 未加载，锚点扫描跳过");
        return results;
    }

    struct Accum
    {
        uintptr_t function;
        int hits;
    };
    std::vector<Accum> accum;

    // 直接在已加载模块内存上扫；client.dll 的 .text 一定可读。
    auto* base = reinterpret_cast<uint8_t*>(module.base);
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE)
    {
        return results;
    }
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(base + dos->e_lfanew);
    auto* section = IMAGE_FIRST_SECTION(nt);

    for (unsigned s = 0; s < nt->FileHeader.NumberOfSections; ++s, ++section)
    {
        if ((section->Characteristics & IMAGE_SCN_MEM_EXECUTE) == 0)
        {
            continue;
        }
        uint8_t* start = base + section->VirtualAddress;
        size_t size = section->Misc.VirtualSize;
        if (size < 8)
        {
            continue;
        }
        for (size_t i = 1; i + 4 <= size; ++i)
        {
            uint32_t value = 0;
            std::memcpy(&value, start + i, 4);
            if (value != offset)
            {
                continue;
            }
            const uint8_t modrm = start[i - 1];
            if ((modrm & 0xC0) != 0x80)
            {
                continue;
            }
            auto hit = reinterpret_cast<uintptr_t>(start + i - 1);
            uintptr_t function = GuessFunctionStart(hit);
            if (!function)
            {
                continue;
            }
            bool merged = false;
            for (auto& item : accum)
            {
                if (item.function == function)
                {
                    ++item.hits;
                    merged = true;
                    break;
                }
            }
            if (!merged)
            {
                accum.push_back(Accum{function, 1});
            }
        }
    }

    for (const auto& item : accum)
    {
        Candidate candidate{};
        candidate.function = item.function;
        candidate.hits = item.hits;
        candidate.size = FunctionSize(item.function);

        std::string touched;
        for (const auto& field : Fields())
        {
            if (CountFieldHits(item.function, candidate.size, field.offset) > 0)
            {
                if (!touched.empty())
                {
                    touched += ",";
                }
                touched += field.name;
                ++candidate.distinct;
            }
        }
        candidate.touched = touched;
        results.push_back(candidate);
    }

    std::sort(results.begin(), results.end(),
              [](const Candidate& a, const Candidate& b) { return a.Score() > b.Score(); });
    if (results.size() > maxCandidates)
    {
        results.resize(maxCandidates);
    }
    return results;
}

std::vector<Candidate> FindByAllOffsets(const std::vector<uint32_t>& required, size_t maxCandidates)
{
    std::vector<Candidate> results;
    if (required.empty())
    {
        return results;
    }
    // 以命中数最少的那个 offset 为种子（最省时间的入口）
    uint32_t seed = required.front();
    std::vector<Candidate> seedHits = FindByOffset(seed, 64);
    for (const auto& candidate : seedHits)
    {
        bool all = true;
        for (uint32_t offset : required)
        {
            if (CountFieldHits(candidate.function, candidate.size, offset) == 0)
            {
                all = false;
                break;
            }
        }
        if (all)
        {
            results.push_back(candidate);
        }
    }
    std::sort(results.begin(), results.end(),
              [](const Candidate& a, const Candidate& b) { return a.Score() > b.Score(); });
    if (results.size() > maxCandidates)
    {
        results.resize(maxCandidates);
    }
    return results;
}

Candidate PickAnchor(const char* purpose, const std::vector<uint32_t>& required, int minScore)
{
    Candidate empty{};
    std::vector<Candidate> candidates = required.size() > 1 ? FindByAllOffsets(required, 8)
                                                            : FindByOffset(required.front(), 8);
    if (candidates.empty())
    {
        Log("[targets] %s: 没有函数同时访问所需字段 -> 放弃（不猜地址）", purpose);
        return empty;
    }
    const Candidate& best = candidates.front();
    if (best.Score() < minScore)
    {
        Log("[targets] %s: 最佳候选分 %d < 门槛 %d -> 放弃。%s", purpose, best.Score(), minScore,
            best.Describe().c_str());
        return empty;
    }
    if (candidates.size() > 1 && candidates[1].Score() == best.Score())
    {
        Log("[targets] %s: 有两个同分候选，存在歧义 -> 放弃。A=%s B=%s", purpose,
            best.Describe().c_str(), candidates[1].Describe().c_str());
        return empty;
    }
    Log("[targets] %s: 选中 %s", purpose, best.Describe().c_str());
    return best;
}

} // namespace feel::hook
