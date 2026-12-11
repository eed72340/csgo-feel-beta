// sig-lab.cpp —— 交互式签名工作台
//
// 背景：CreateMove 在 39 MB 的 client.dll 里没有唯一可识别的字节特征。
// 硬找特征码只会得到一个「碰巧这个版本能命中」的字符串，下次更新就废。
// 正确做法是把「定位」拆成两层：
//   1) 结构锚点：字符串引用（"cl: CreateMove - ..." / "CUserCmd"）、vtable、
//      调用关系 —— 这些跨版本相对稳定，因为它们是逻辑而不是字节。
//   2) 字节签名：由人确认候选之后，从函数开头采样，自动把 rel32 / disp32 /
//      imm32 打野，然后当场验证「唯一、打得进、打野合理」，再落盘成 ini。
//
// 用法：
//   sig-lab.exe                    交互式（默认扫描 client.dll）
//   sig-lab.exe --list             只列候选，不交互
//   sig-lab.exe --auto             自动取分最高的候选并写 ini（CI 用）
//   sig-lab.exe --verify FILE      用 ini 里的签名重新扫一遍，报告命中数与 RVA
//   sig-lab.exe --dll PATH --out PATH
//
// 这个工具只读文件，不注入、不改内存。

#define NOMINMAX
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <map>
#include <set>
#include <string>
#include <vector>

#include "../src/sig_build.h"

namespace
{
struct Section
{
    std::string name;
    uint32_t va = 0;
    uint32_t virtualSize = 0;
    uint32_t rawPtr = 0;
    uint32_t rawSize = 0;
    uint32_t characteristics = 0;
    bool Executable() const { return (characteristics & 0x20000000u) != 0; }
    uint32_t Limit() const { return (std::max)(virtualSize, rawSize); }
};

struct PeFile
{
    std::vector<uint8_t> bytes;
    uint32_t imageBase = 0;
    uint32_t sizeOfImage = 0;
    uint32_t timeStamp = 0;
    std::vector<Section> sections;

    bool Load(const char* path)
    {
        FILE* file = nullptr;
        if (fopen_s(&file, path, "rb") || !file)
        {
            std::printf("[sig-lab] 打不开 %s\n", path);
            return false;
        }
        fseek(file, 0, SEEK_END);
        const long size = ftell(file);
        fseek(file, 0, SEEK_SET);
        if (size <= 0)
        {
            fclose(file);
            return false;
        }
        bytes.resize(static_cast<size_t>(size));
        const size_t read = fread(bytes.data(), 1, bytes.size(), file);
        fclose(file);
        if (read != bytes.size()) return false;
        if (!Parse()) return false;
        return true;
    }

    bool Parse()
    {
        if (bytes.size() < 0x100) return false;
        if (bytes[0] != 'M' || bytes[1] != 'Z') return false;
        const uint32_t peOffset = ReadU32(0x3C);
        if (peOffset + 0x40 > bytes.size()) return false;
        if (ReadU32(peOffset) != 0x00004550u) return false; // "PE\0\0"
        const uint16_t sectionCount = ReadU16(peOffset + 6);
        const uint16_t optionalSize = ReadU16(peOffset + 20);
        const uint32_t optional = peOffset + 24;
        const uint16_t magic = ReadU16(optional);
        imageBase = (magic == 0x20Bu) ? ReadU32(optional + 24) : ReadU32(optional + 28);
        sizeOfImage = ReadU32(optional + 56);
        timeStamp = ReadU32(peOffset + 8);
        const uint32_t table = optional + optionalSize;
        for (uint16_t i = 0; i < sectionCount; ++i)
        {
            const uint32_t at = table + static_cast<uint32_t>(i) * 40;
            if (at + 40 > bytes.size()) return false;
            Section section;
            char name[9] = {};
            std::memcpy(name, bytes.data() + at, 8);
            section.name = name;
            section.virtualSize = ReadU32(at + 8);
            section.va = ReadU32(at + 12);
            section.rawSize = ReadU32(at + 16);
            section.rawPtr = ReadU32(at + 20);
            section.characteristics = ReadU32(at + 36);
            sections.push_back(section);
        }
        return !sections.empty();
    }

    uint16_t ReadU16(size_t at) const
    {
        uint16_t value = 0;
        if (at + 2 <= bytes.size()) std::memcpy(&value, bytes.data() + at, 2);
        return value;
    }
    uint32_t ReadU32(size_t at) const
    {
        uint32_t value = 0;
        if (at + 4 <= bytes.size()) std::memcpy(&value, bytes.data() + at, 4);
        return value;
    }

    const Section* FindSection(uint32_t rva) const
    {
        for (const auto& section : sections)
        {
            if (rva >= section.va && rva < section.va + section.Limit()) return &section;
        }
        return nullptr;
    }
    int64_t RvaToOffset(uint32_t rva) const
    {
        const Section* section = FindSection(rva);
        if (!section) return -1;
        return static_cast<int64_t>(section->rawPtr) + (rva - section->va);
    }
    bool RvaToOffsetChecked(uint32_t rva, uint32_t length) const
    {
        const int64_t offset = RvaToOffset(rva);
        return offset >= 0 && static_cast<size_t>(offset) + length <= bytes.size();
    }
    const Section* TextSection() const
    {
        for (const auto& section : sections)
        {
            if (section.name == ".text") return &section;
        }
        for (const auto& section : sections)
        {
            if (section.Executable()) return &section;
        }
        return nullptr;
    }
};

// x64 的可执行文件带 .pdata（RUNTIME_FUNCTION 表），里面是权威的函数起止 RVA。
// 用它比「往回找 0xCC 填充」可靠得多：填充可能出现在函数内部（对齐、跳转表后）。
struct FuncRange
{
    uint32_t begin = 0;
    uint32_t end = 0;
};

std::vector<FuncRange> LoadFunctions(const PeFile& pe, const Section& text)
{
    std::vector<FuncRange> ranges;
    for (const auto& section : pe.sections)
    {
        if (section.name != ".pdata" && !(section.characteristics & 0x40000000u)) continue;
        if (section.name != ".pdata") continue;
        const size_t count = section.rawSize / 12;
        for (size_t i = 0; i < count; ++i)
        {
            const size_t at = static_cast<size_t>(section.rawPtr) + i * 12;
            if (at + 12 > pe.bytes.size()) break;
            FuncRange range;
            std::memcpy(&range.begin, pe.bytes.data() + at, 4);
            std::memcpy(&range.end, pe.bytes.data() + at + 4, 4);
            if (range.begin < text.va || range.begin >= text.va + text.rawSize) continue;
            if (range.end <= range.begin || range.end - range.begin > 0x20000) continue;
            ranges.push_back(range);
        }
    }
    std::sort(ranges.begin(), ranges.end(),
              [](const FuncRange& a, const FuncRange& b) { return a.begin < b.begin; });
    // .pdata 里同一函数可能有多个条目（冷片段 / 分块 unwind），它们会互相重叠。
    // 不合并的话二分命中的是「最后一个 begin」，会得到一个假的中段起点。
    // MSVC 的 PGO 会把一个函数拆成「热段 / 冷段」并各给一条 .pdata 记录，
    // 于是 0xD04140 这种真正的函数入口只有 30 字节，后面紧跟一条「继续」的记录。
    // 判据：上一条的结束处不是 ret/jmp/int3，就说明代码还在往下走 → 合并。
    auto terminator = [&pe](uint32_t end) {
        const int64_t offset = pe.RvaToOffset(end - 1);
        if (offset < 0) return true;
        const uint8_t byte = pe.bytes[static_cast<size_t>(offset)];
        return byte == 0xC3 || byte == 0xC2 || byte == 0xCC || byte == 0xEB || byte == 0xE9;
    };
    std::vector<FuncRange> merged;
    for (const auto& range : ranges)
    {
        if (!merged.empty())
        {
            FuncRange& last = merged.back();
            const bool overlap = range.begin < last.end;
            const bool chain = range.begin == last.end && !terminator(range.begin);
            if (overlap || chain)
            {
                if (range.end > last.end) last.end = range.end;
                continue;
            }
        }
        merged.push_back(range);
    }
    return merged;
}

const FuncRange* FindFunction(const std::vector<FuncRange>& ranges, uint32_t rva)
{
    // 找最后一个 begin <= rva 的项，再看 rva 是否落在 [begin, end)
    size_t low = 0;
    size_t high = ranges.size();
    while (low < high)
    {
        const size_t mid = (low + high) / 2;
        if (ranges[mid].begin <= rva) low = mid + 1;
        else high = mid;
    }
    if (low == 0) return nullptr;
    const FuncRange& candidate = ranges[low - 1];
    if (rva >= candidate.begin && rva < candidate.end) return &candidate;
    return nullptr;
}

struct Candidate
{
    uint32_t functionRva = 0;
    uint32_t size = 0;
    uint32_t refCount = 0;
    std::set<std::string> anchors;
    std::vector<uint32_t> refRvus;
    int Score() const
    {
        int score = static_cast<int>(anchors.size()) * 5 + static_cast<int>(refRvus.size()) * 3;
        if (size >= 0x100 && size <= 0x4000) score += 4; // 主循环量级
        if (size >= 0x400) score += 8;
        return score;
    }
    std::string AnchorText() const
    {
        std::string text;
        for (const auto& anchor : anchors)
        {
            if (!text.empty()) text += " | ";
            text += anchor;
        }
        return text;
    }
};

struct SigResult
{
    feel::sig::Signature signature;
    int matches = 0;
    bool unique = false;
    int length = 0;
};

uint32_t GuessFunctionStart(const PeFile& pe, const Section& text, uint32_t rva)
{
    const int64_t offset = pe.RvaToOffset(rva);
    if (offset < 0) return 0;
    int64_t at = offset - 1;
    const int64_t floor = static_cast<int64_t>(text.rawPtr);
    int steps = 0;
    while (at > floor && steps < 0x3000)
    {
        if (pe.bytes[static_cast<size_t>(at)] == 0xCC)
        {
            // 向左扫到这段填充的左端确认长度 >= 4，函数真正的入口是这段填充的右端 +1。
            int64_t back = at;
            while (back > floor && pe.bytes[static_cast<size_t>(back)] == 0xCC) --back;
            if (at - back >= 4)
            {
                return text.va + static_cast<uint32_t>(at + 1 - floor);
            }
        }
        --at;
        ++steps;
    }
    return 0;
}

uint32_t FunctionSize(const PeFile& pe, const Section& text, uint32_t rva, uint32_t maxScan = 0x4000)
{
    const int64_t offset = pe.RvaToOffset(rva);
    if (offset < 0) return 0;
    const int64_t limit = std::min<int64_t>(static_cast<int64_t>(text.rawPtr) + text.rawSize,
                                            static_cast<int64_t>(offset) + maxScan);
    int64_t at = offset;
    int run = 0;
    while (at < limit)
    {
        const uint8_t byte = pe.bytes[static_cast<size_t>(at)];
        run = (byte == 0xCC) ? run + 1 : 0;
        if (run >= 4) return static_cast<uint32_t>(at - 3 - offset);
        ++at;
    }
    return static_cast<uint32_t>(limit - offset);
}

std::vector<uint32_t> FindStringRvas(const PeFile& pe, const std::string& needle)
{
    std::vector<uint32_t> found;
    size_t at = 0;
    while (at < pe.bytes.size())
    {
        const void* hit = std::memchr(pe.bytes.data() + at, needle[0], pe.bytes.size() - at);
        if (!hit) break;
        const size_t index = static_cast<size_t>(static_cast<const uint8_t*>(hit) - pe.bytes.data());
        if (index + needle.size() <= pe.bytes.size() &&
            std::memcmp(pe.bytes.data() + index, needle.data(), needle.size()) == 0)
        {
            for (const auto& section : pe.sections)
            {
                if (index >= section.rawPtr && index < static_cast<size_t>(section.rawPtr) + section.rawSize)
                {
                    found.push_back(section.va + static_cast<uint32_t>(index - section.rawPtr));
                    break;
                }
            }
        }
        at = index + 1;
    }
    return found;
}

// 保险起见再补一层：只要是「包含 token 的可打印 C 字符串」，把它的起点也算锚点。
// 原因：日志串前缀可能各不相同（"cl: CreateMove - ..." 之外还有别的），
// 只按固定前缀找会漏掉真正的 CreateMove 函数体。
std::vector<uint32_t> FindStringsContaining(const PeFile& pe, const std::string& token)
{
    std::vector<uint32_t> found;
    if (token.empty()) return found;
    size_t at = 0;
    while (at + token.size() <= pe.bytes.size())
    {
        const void* hit = std::memchr(pe.bytes.data() + at, token[0], pe.bytes.size() - at);
        if (!hit) break;
        const size_t index = static_cast<size_t>(static_cast<const uint8_t*>(hit) - pe.bytes.data());
        at = index + 1;
        if (index + token.size() > pe.bytes.size()) break;
        if (std::memcmp(pe.bytes.data() + index, token.data(), token.size()) != 0) continue;

        // 往回走到字符串开头（前一个 NUL 之后）
        size_t start = index;
        while (start > 0 && pe.bytes[start - 1] != 0 && pe.bytes[start - 1] >= 0x20) --start;
        // 校验整段可打印，避免把代码字节当成字符串
        size_t length = 0;
        while (start + length < pe.bytes.size() && pe.bytes[start + length] >= 0x20 &&
               pe.bytes[start + length] < 0x7F)
        {
            ++length;
        }
        if (length < 6) continue;
        for (const auto& section : pe.sections)
        {
            if (start >= section.rawPtr && start < static_cast<size_t>(section.rawPtr) + section.rawSize)
            {
                found.push_back(section.va + static_cast<uint32_t>(start - section.rawPtr));
                break;
            }
        }
    }
    return found;
}

// 暴力扫 rip 相对引用：把每个位置当成 disp32，看 target 是否落在字符串表里。
std::vector<std::pair<uint32_t, std::string>> FindStringRefs(const PeFile& pe, const Section& text,
                                                             const std::map<uint32_t, std::string>& targets)
{
    std::vector<std::pair<uint32_t, std::string>> refs;
    const size_t begin = text.rawPtr;
    const size_t end = static_cast<size_t>(text.rawPtr) + text.rawSize;
    for (size_t i = begin; i + 4 <= end; ++i)
    {
        int32_t disp = 0;
        std::memcpy(&disp, pe.bytes.data() + i, 4);
        if (disp == 0) continue;
        const uint32_t nextRva = text.va + static_cast<uint32_t>(i + 4 - begin);
        const uint32_t target = nextRva + static_cast<uint32_t>(disp);
        const auto it = targets.find(target);
        if (it == targets.end()) continue;
        const uint32_t refRva = text.va + static_cast<uint32_t>(i - begin);
        // 同一个 target 常有两条引用（log 前有格式化串），只保留函数级分组即可，但要能看见全部。
        std::printf("  [ref] 0x%X -> 0x%X (%s)\n", refRva, target, it->second.c_str());
        refs.emplace_back(refRva, it->second);
    }
    return refs;
}

std::vector<Candidate> BuildCandidates(const PeFile& pe, const Section& text,
                                       const std::vector<std::string>& needles)
{
    std::map<uint32_t, std::string> targets;
    for (const auto& needle : needles)
    {
        for (uint32_t rva : FindStringRvas(pe, needle)) targets.emplace(rva, needle);
    }
    for (uint32_t rva : FindStringsContaining(pe, "CreateMove")) targets.emplace(rva, "CreateMove*");
    std::printf("[sig-lab] 字符串命中 %zu 条（%zu 种）\n", targets.size(), needles.size());
    for (const auto& [rva, needle] : targets)
    {
        std::printf("  [str] 0x%X <- %s\n", rva, needle.c_str());
    }
    const auto refs = FindStringRefs(pe, text, targets);
    std::printf("[sig-lab] .text 里的引用点 %zu 个\n", refs.size());

    // .pdata 是权威函数边界；没有 .pdata 时才退回 0xCC 填充启发式（不可靠，只作兜底）。
    const std::vector<FuncRange> ranges = LoadFunctions(pe, text);
    std::printf("[sig-lab] .pdata 函数表 %zu 条\n", ranges.size());

    std::map<uint32_t, Candidate> byFunction;
    for (const auto& ref : refs)
    {
        const FuncRange* range = FindFunction(ranges, ref.first);
        uint32_t start = 0;
        uint32_t size = 0;
        if (range)
        {
            start = range->begin;
            size = range->end - range->begin;
        }
        else
        {
            start = GuessFunctionStart(pe, text, ref.first);
            size = start ? FunctionSize(pe, text, start) : 0;
        }
        if (!start || start >= text.va + text.rawSize) continue;
        Candidate& candidate = byFunction[start];
        candidate.functionRva = start;
        candidate.size = size;
        candidate.anchors.insert(ref.second);
        candidate.refRvus.push_back(ref.first);
    }
    std::vector<Candidate> out;
    for (auto& [rva, candidate] : byFunction)
    {
        if (!candidate.size) candidate.size = FunctionSize(pe, text, rva);
        out.push_back(candidate);
    }
    std::sort(out.begin(), out.end(),
              [](const Candidate& a, const Candidate& b) { return a.Score() > b.Score(); });
    return out;
}

SigResult MakeSignature(const PeFile& pe, const Section& text, uint32_t functionRva, int minLen = 24,
                        int maxLen = 192)
{
    SigResult result;
    const int64_t offset = pe.RvaToOffset(functionRva);
    if (offset < 0) return result;
    const uint8_t* code = pe.bytes.data() + offset;
    const size_t avail = pe.bytes.size() - static_cast<size_t>(offset);
    std::vector<size_t> hits;
    for (int want = minLen; want <= maxLen; want += 4)
    {
        feel::sig::Signature candidate;
        if (!feel::sig::Build(code, avail, want, candidate)) break;
        const size_t textOffset = text.rawPtr;
        const uint8_t* haystack = pe.bytes.data() + textOffset;
        const int matches = feel::sig::FindAll(haystack, text.rawSize, candidate, hits, 8);
        if (matches == 1)
        {
            result.signature = candidate;
            result.matches = matches;
            result.unique = true;
            result.length = candidate.Length();
            return result;
        }
        result.signature = candidate;
        result.matches = matches;
        result.length = candidate.Length();
    }
    return result;
}

bool WriteIni(const char* path, uint32_t functionRva, const SigResult& result, const std::string& anchor)
{
    FILE* file = nullptr;
    if (fopen_s(&file, path, "wb") || !file) return false;
    std::fprintf(file, "# 由 sig-lab 生成，可删。运行时 createmove_sig 唯一命中才启用。\n");
    std::fprintf(file, "# 生成时间：%s", __TIMESTAMP__);
    std::fprintf(file, "# 结构锚点（跨版本更稳，作为校验用）：%s\n", anchor.c_str());
    std::fprintf(file, "createmove_rva = 0x%X\n", functionRva);
    std::fprintf(file, "createmove_sig = %s\n", result.signature.Format().c_str());
    std::fprintf(file, "createmove_len = %d\n", result.length);
    std::fclose(file);
    return true;
}

bool ReadIniSig(const char* path, std::string& sigOut, uint32_t& rvaOut)
{
    FILE* file = nullptr;
    if (fopen_s(&file, path, "rb") || !file) return false;
    char line[4096];
    bool haveSig = false;
    while (fgets(line, sizeof(line), file))
    {
        char key[128] = {};
        char value[3000] = {};
        if (std::sscanf(line, " %127[a-zA-Z0-9_] = %2999[^\r\n]", key, value) != 2) continue;
        if (std::strcmp(key, "createmove_sig") == 0)
        {
            sigOut = value;
            haveSig = true;
        }
        else if (std::strcmp(key, "createmove_rva") == 0)
        {
            rvaOut = static_cast<uint32_t>(std::strtoul(value, nullptr, 16));
        }
    }
    fclose(file);
    return haveSig;
}

// 变异测试：证明签名「真的在保护我们关心的那几十个字节」。
void MutateTest(const PeFile& pe, const Section& text, uint32_t functionRva, const SigResult& result)
{
    std::vector<uint8_t> copy = pe.bytes;
    const int64_t offset = pe.RvaToOffset(functionRva);
    if (offset < 0) return;
    std::vector<size_t> hits;
    const uint8_t* haystack = copy.data() + text.rawPtr;

    // 1) 改函授开头第 2 个字节 -> 必须不再在原点命中
    // 找一个「签名里没打野」的字节来改，才能证明签名真的在约束它。
    size_t insideIndex = 0;
    for (size_t i = 0; i < result.signature.mask.size(); ++i)
    {
        if (result.signature.mask[i]) { insideIndex = i; break; }
    }
    const size_t inside = static_cast<size_t>(offset) + insideIndex;
    copy[inside] ^= 0xFF;
    const int afterInside = feel::sig::FindAll(haystack, text.rawSize, result.signature, hits, 8);
    copy[inside] ^= 0xFF;
    std::printf("  [mutate] 改签名内 1 字节 -> 命中 %d（期望 0）\n", afterInside);

    // 2) 改函数外很远处 1 字节 -> 必须仍然唯一命中
    const size_t elsewhere = (offset > 0x10000 ? 0x1000 : copy.size() / 2);
    copy[elsewhere] ^= 0xFF;
    const int afterFar = feel::sig::FindAll(haystack, text.rawSize, result.signature, hits, 8);
    copy[elsewhere] ^= 0xFF;
    std::printf("  [mutate] 改别处 1 字节 -> 命中 %d（期望 1）\n", afterFar);
}

void PrintCandidate(const PeFile& pe, const Section& text, const Candidate& candidate, int index)
{
    std::printf("  [%2d] rva=0x%06X size=%5u score=%2d anchors=%s\n", index, candidate.functionRva,
                candidate.size, candidate.Score(), candidate.AnchorText().c_str());
    const int64_t offset = pe.RvaToOffset(candidate.functionRva);
    if (offset < 0) return;
    std::printf("       prologue:");
    for (int i = 0; i < 16; ++i) std::printf(" %02X", pe.bytes[static_cast<size_t>(offset) + i]);
    std::printf("\n");
}

int RunAuto(const PeFile& pe, const Section& text, const char* outPath, bool mutateTest)
{
    const std::vector<std::string> needles{"cl: CreateMove - ", "CUserCmd", "m_flForwardMove"};
    const auto candidates = BuildCandidates(pe, text, needles);
    if (candidates.empty())
    {
        std::printf("[sig-lab] 没有候选；结构锚点全部落空\n");
        return 2;
    }
    for (size_t i = 0; i < candidates.size(); ++i) PrintCandidate(pe, text, candidates[i], static_cast<int>(i));
    int best = 0;
    SigResult result;
    for (size_t i = 0; i < candidates.size(); ++i)
    {
        const SigResult candidate = MakeSignature(pe, text, candidates[i].functionRva);
        std::printf("  [sig] rva=0x%06X len=%d wild=%d matches=%d\n", candidates[i].functionRva,
                    candidate.length, candidate.signature.Wildcards(), candidate.matches);
        if (candidate.unique)
        {
            best = static_cast<int>(i);
            result = candidate;
            break;
        }
    }
    if (!result.unique)
    {
        std::printf("[sig-lab] 到 %d 字节仍不唯一，放弃（不写 ini）\n", result.length);
        return 3;
    }
    std::printf("\n[sig-lab] 选定 rva=0x%X，签名：\n%s\n", candidates[best].functionRva,
                result.signature.Format().c_str());
    if (mutateTest) MutateTest(pe, text, candidates[best].functionRva, result);
    if (outPath && *outPath)
    {
        if (WriteIni(outPath, candidates[best].functionRva, result, candidates[best].AnchorText()))
        {
            std::printf("[sig-lab] 已写入 %s\n", outPath);
        }
        else
        {
            std::printf("[sig-lab] 写 %s 失败\n", outPath);
            return 4;
        }
    }
    return 0;
}

int RunVerify(const PeFile& pe, const Section& text, const char* sigPath)
{
    std::string sigText;
    uint32_t expected = 0;
    if (!ReadIniSig(sigPath, sigText, expected))
    {
        std::printf("[verify] %s 里没有 createmove_sig\n", sigPath);
        return 2;
    }
    feel::sig::Signature signature;
    if (!feel::sig::Signature::Parse(sigText, signature))
    {
        std::printf("[verify] 签名解析失败：%s\n", sigText.c_str());
        return 3;
    }
    std::vector<size_t> hits;
    const int matches =
        feel::sig::FindAll(pe.bytes.data() + text.rawPtr, text.rawSize, signature, hits, 16);
    std::printf("[verify] 命中 %d 处\n", matches);
    for (size_t i = 0; i < hits.size(); ++i)
    {
        const uint32_t rva = text.va + static_cast<uint32_t>(hits[i]);
        std::printf("         0x%06X%s\n", rva, (rva == expected) ? "  <- ini 记录的位置" : "");
    }
    return matches == 1 ? 0 : 1;
}
} // namespace

int main(int argc, char** argv)
{
    SetConsoleOutputCP(CP_UTF8);
    const char* dll = "E:\\SteamLibrary\\steamapps\\common\\Counter-Strike Global Offensive\\game\\csgo\\bin\\win64\\client.dll";
    const char* out = "csgo_feel.sig.ini";
    const char* verify = nullptr;
    bool autoMode = false;
    bool listOnly = false;
    bool mutateTest = true;

    for (int i = 1; i < argc; ++i)
    {
        const char* arg = argv[i];
        if (std::strcmp(arg, "--dll") == 0 && i + 1 < argc) dll = argv[++i];
        else if (std::strcmp(arg, "--out") == 0 && i + 1 < argc) out = argv[++i];
        else if (std::strcmp(arg, "--verify") == 0 && i + 1 < argc) verify = argv[++i];
        else if (std::strcmp(arg, "--auto") == 0) autoMode = true;
        else if (std::strcmp(arg, "--list") == 0) listOnly = true;
        else if (std::strcmp(arg, "--no-mutate") == 0) mutateTest = false;
    }

    PeFile pe;
    if (!pe.Load(dll))
    {
        std::printf("[sig-lab] 读取失败：%s\n", dll);
        return 1;
    }
    const Section* text = pe.TextSection();
    if (!text)
    {
        std::printf("[sig-lab] 没有可执行节\n");
        return 1;
    }
    std::printf("[sig-lab] %s\n  imageBase=0x%llX sizeOfImage=0x%X timestamp=0x%08X .text rva=0x%X size=0x%X\n",
                dll, static_cast<unsigned long long>(pe.imageBase), pe.sizeOfImage, pe.timeStamp, text->va,
                text->rawSize);

    if (verify) return RunVerify(pe, *text, verify);
    if (autoMode || listOnly)
    {
        const int code = RunAuto(pe, *text, listOnly ? nullptr : out, mutateTest && !listOnly);
        return listOnly ? (code == 0 ? 0 : code) : code;
    }

    const std::vector<std::string> needles{"cl: CreateMove - ", "CUserCmd", "m_flForwardMove"};
    const auto candidates = BuildCandidates(pe, *text, needles);
    if (candidates.empty())
    {
        std::printf("[sig-lab] 没有候选\n");
        return 2;
    }
    std::printf("\n候选（按结构锚点打分）：\n");
    for (size_t i = 0; i < candidates.size(); ++i) PrintCandidate(pe, *text, candidates[i], static_cast<int>(i));
    std::printf("\n输入序号确认（回车=0，q=退出）：");
    char line[64] = {};
    if (!fgets(line, sizeof(line), stdin)) return 0;
    if (line[0] == 'q' || line[0] == 'Q') return 0;
    const int index = (line[0] == '\n' || line[0] == '\r' || line[0] == 0) ? 0 : std::atoi(line);
    if (index < 0 || static_cast<size_t>(index) >= candidates.size())
    {
        std::printf("[sig-lab] 序号越界\n");
        return 2;
    }
    const Candidate& chosen = candidates[static_cast<size_t>(index)];
    SigResult result = MakeSignature(pe, *text, chosen.functionRva);
    if (!result.unique)
    {
        std::printf("[sig-lab] 该候选到 %d 字节仍不唯一（命中 %d），不落盘\n", result.length, result.matches);
        return 3;
    }
    std::printf("\n签名（%d 字节，打野 %d）：\n%s\n", result.length, result.signature.Wildcards(),
                result.signature.Format().c_str());
    if (mutateTest) MutateTest(pe, *text, chosen.functionRva, result);
    if (WriteIni(out, chosen.functionRva, result, chosen.AnchorText()))
    {
        std::printf("[sig-lab] 已写入 %s\n", out);
    }
    return 0;
}