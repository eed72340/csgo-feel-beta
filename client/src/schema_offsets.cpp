#include "schema_offsets.h"

#include <cstring>
#include <vector>

namespace feel::schema
{
namespace
{
constexpr size_t kDescriptorSize = 0x20;
constexpr size_t kNameOffset = 0x10;   // name* 在描述符里的位置
constexpr uint32_t kMaxFieldOffset = 0x80000;
constexpr uint32_t kMaxFlags = 0x0F;

struct NameSpec
{
    const char* name;
    uint32_t FieldOffsets::*member;
};

constexpr NameSpec kSpecs[] = {
    { "m_lifeState", &FieldOffsets::lifeState },
    { "m_fFlags", &FieldOffsets::flags },
    { "m_vecAbsVelocity", &FieldOffsets::velocity },
    { "m_angEyeAngles", &FieldOffsets::eyeAngles },
    { "m_pWeaponServices", &FieldOffsets::weaponServices },
    { "m_hActiveWeapon", &FieldOffsets::activeWeapon },
    { "m_AttributeManager", &FieldOffsets::attributeManager },
    { "m_Item", &FieldOffsets::item },
    { "m_iItemDefinitionIndex", &FieldOffsets::itemDefinitionIndex },
    { "m_iClip1", &FieldOffsets::clip },
    { "m_bInReload", &FieldOffsets::inReload },
};
constexpr size_t kSpecCount = sizeof(kSpecs) / sizeof(kSpecs[0]);

uint32_t ReadU32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint64_t ReadU64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

// 在镜像里找「恰好等于 value」的 8 字节小端值（即描述符里的 name*）。
// 用 memchr 先按最低字节筛，避免对 39MB 逐个比较。
void FindQwords(const uint8_t* image, size_t size, uint64_t value, std::vector<size_t>& out,
                size_t maxOut = 8)
{
    if (!image || size < 8) return;
    const uint8_t low = static_cast<uint8_t>(value & 0xFF);
    size_t cursor = 0;
    while (cursor + 8 <= size && out.size() < maxOut)
    {
        const void* hit = std::memchr(image + cursor, low, size - cursor - 7);
        if (!hit) return;
        const size_t at = static_cast<size_t>(static_cast<const uint8_t*>(hit) - image);
        if (ReadU64(image + at) == value) out.push_back(at);
        cursor = at + 1;
    }
}

// 描述符基址 descPos，其 name* 已等于 nameRva。四条自洽检查全过才返回 true。
bool ValidateDescriptor(const uint8_t* image, size_t size, uintptr_t imageBase, size_t descPos,
                        uintptr_t nameRva, uint32_t& outOffset)
{
    if (descPos + kDescriptorSize > size) return false;

    const uint32_t offset = ReadU32(image + descPos);
    const uint32_t flags = ReadU32(image + descPos + 4);
    const uint64_t type = ReadU64(image + descPos + 8);
    const uint64_t name = ReadU64(image + descPos + kNameOffset);

    if (name != static_cast<uint64_t>(nameRva)) return false;
    if (offset >= kMaxFieldOffset) return false;
    if (flags > kMaxFlags) return false;
    if (type != 0)
    {
        // type* 要么为空，要么落在本模块内。
        if (type < imageBase || type >= imageBase + size) return false;
    }
    outOffset = offset;
    return true;
}

// 收集某个字段名已定位到的名字 RVA 处的所有合法候选
// （跨多个类可能同名，例如 m_fFlags 0x62 / 0x3EC）。
void CollectFromRva(const uint8_t* image, size_t size, uintptr_t imageBase, uintptr_t nameRva,
                    std::vector<uint32_t>& outOffsets, size_t maxCandidates = 4)
{
    outOffsets.clear();
    if (!nameRva) return;

    std::vector<size_t> refs;
    FindQwords(image, size, static_cast<uint64_t>(nameRva), refs);
    for (size_t at : refs)
    {
        if (at < kNameOffset) continue;
        uint32_t offset = 0;
        if (!ValidateDescriptor(image, size, imageBase, at - kNameOffset, nameRva, offset))
        {
            continue;
        }
        bool duplicate = false;
        for (uint32_t existing : outOffsets)
        {
            if (existing == offset) { duplicate = true; break; }
        }
        if (!duplicate) outOffsets.push_back(offset);
        if (outOffsets.size() >= maxCandidates) return;
    }
}

// 单趟扫镜像，一次性定位所有字段名的字符串 RVA。
// 逐个名字各扫一遍 39MB 会让启动多花近一秒；这里按 'm_' 前缀剪枝后只比对长度匹配的名字。
void LocateNames(const uint8_t* image, size_t size, uintptr_t imageBase, uintptr_t* outRvas)
{
    for (size_t k = 0; k < kSpecCount; ++k) outRvas[k] = 0;

    size_t remaining = kSpecCount;
    for (size_t i = 0; i + 2 < size && remaining; ++i)
    {
        if (image[i] != 'm' || image[i + 1] != '_') continue;
        for (size_t k = 0; k < kSpecCount; ++k)
        {
            if (outRvas[k]) continue;
            const char* name = kSpecs[k].name;
            const size_t len = std::strlen(name);
            if (i + len + 1 > size) continue;
            if (std::memcmp(image + i, name, len) != 0) continue;
            if (image[i + len] != 0) continue;
            outRvas[k] = imageBase + i;
            --remaining;
        }
    }
}

// 收集某个字段名的所有合法候选（`FindField` 单字段入口用；内部自己找字符串）。
void CollectCandidates(const uint8_t* image, size_t size, uintptr_t imageBase, const char* name,
                       std::vector<uint32_t>& outOffsets, size_t maxCandidates = 4)
{
    outOffsets.clear();
    const size_t nameLen = std::strlen(name);

    // 一遍扫镜像找该名字的出现位置（要求紧随 NUL，排除更长字符串的前缀）。
    std::vector<uintptr_t> stringRvas;
    for (size_t i = 0; i + nameLen + 1 <= size; ++i)
    {
        if (image[i] != name[0]) continue;
        if (std::memcmp(image + i, name, nameLen) != 0) continue;
        if (image[i + nameLen] != 0) continue;
        stringRvas.push_back(imageBase + i);
        if (stringRvas.size() >= 4) break;
    }

    for (uintptr_t nameRva : stringRvas)
    {
        std::vector<uint32_t> found;
        CollectFromRva(image, size, imageBase, nameRva, found, maxCandidates);
        for (uint32_t offset : found)
        {
            bool duplicate = false;
            for (uint32_t existing : outOffsets)
            {
                if (existing == offset) { duplicate = true; break; }
            }
            if (!duplicate) outOffsets.push_back(offset);
            if (outOffsets.size() >= maxCandidates) return;
        }
    }
}

} // namespace

bool FieldOffsets::Complete() const
{
    // 组合路径（attributeManager/item/itemDefinitionIndex）只对某些 build 成立；
    // 有的 build 直接给 itemDefinitionIndex 偏移、把前两段留 0，所以这里只要求最终值非零。
    return lifeState && flags && velocity && eyeAngles && weaponServices && activeWeapon &&
           itemDefinitionIndex && clip && inReload;
}

bool FindField(const uint8_t* image, size_t size, uintptr_t imageBase, const char* name,
               uint32_t& outOffset)
{
    if (!image || !size || !name) return false;
    std::vector<uint32_t> candidates;
    CollectCandidates(image, size, imageBase, name, candidates);
    if (candidates.size() != 1) return false;
    outOffset = candidates.front();
    return true;
}

int FindFields(const uint8_t* image, size_t size, uintptr_t imageBase, FieldOffsets& out,
               const FieldOffsets* baseline)
{
    if (!image || !size) return 0;

    uintptr_t nameRvas[kSpecCount] = {};
    LocateNames(image, size, imageBase, nameRvas);

    int resolved = 0;
    for (size_t i = 0; i < kSpecCount; ++i)
    {
        const NameSpec& spec = kSpecs[i];
        std::vector<uint32_t> candidates;
        CollectFromRva(image, size, imageBase, nameRvas[i], candidates);
        if (candidates.empty())
        {
            // 单趟定位没命中（同名串出现多次 / 名字被拆进别的节）：回退到逐名扫描。
            CollectCandidates(image, size, imageBase, spec.name, candidates);
        }

        uint32_t chosen = 0;
        if (candidates.size() == 1)
        {
            chosen = candidates.front();
        }
        else if (candidates.size() > 1 && baseline)
        {
            // 多类同名字段：优先取与已知 build 基准一致的那个。
            // 找不到基准值就放弃（宁可回退到 build 表，也不猜）。
            const uint32_t known = (baseline->*(spec.member));
            for (uint32_t candidate : candidates)
            {
                if (candidate == known) { chosen = candidate; break; }
            }
        }

        if (!chosen) continue;
        out.*(spec.member) = chosen;
        ++resolved;
    }
    return resolved;
}

} // namespace feel::schema