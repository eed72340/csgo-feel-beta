// schema_offsets_test.cpp —— 离线断言 schema 描述符解析。
//
// 只构造内存里的假镜像，不需要游戏、不需要 Windows API。
// 这一层是「未知 build 的字段初值 + 已验证 build 的交叉检查」，
// 坏了必须立刻在回归里掉，而不是进游戏才发现读到脏字段。
//
// 注意：这里不测「从机器码签名找全局」——那条路已被真机证伪
// （会把另一个子系统的同类解析器当成取本地 pawn 的函数）。

#include "../client/src/schema_offsets.h"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
constexpr uintptr_t kBase = 0x180000000ull;

void PutU32(std::vector<uint8_t>& image, size_t at, uint32_t v)
{
    std::memcpy(image.data() + at, &v, 4);
}

void PutU64(std::vector<uint8_t>& image, size_t at, uint64_t v)
{
    std::memcpy(image.data() + at, &v, 8);
}

void PutCStr(std::vector<uint8_t>& image, size_t at, const char* text)
{
    const size_t len = std::strlen(text);
    std::memcpy(image.data() + at, text, len + 1);
}

// 描述符：+0 offset / +4 flags / +8 type* / +0x10 name* / +0x18 meta
void PutDescriptor(std::vector<uint8_t>& image, size_t at, uint32_t offset, uint32_t flags,
                   uint64_t typePtr, uint64_t namePtr)
{
    PutU32(image, at, offset);
    PutU32(image, at + 4, flags);
    PutU64(image, at + 8, typePtr);
    PutU64(image, at + 0x10, namePtr);
    PutU64(image, at + 0x18, 0);
}

std::vector<uint8_t> BuildImage()
{
    std::vector<uint8_t> image(0x2000, 0);

    PutCStr(image, 0x100, "m_angEyeAngles");
    PutCStr(image, 0x140, "m_fFlags");
    PutCStr(image, 0x180, "m_iClip1");
    PutCStr(image, 0x1C0, "m_notAField");

    // 唯一描述符；type 指向模块内，验证「type 在模块内」也算合法。
    PutDescriptor(image, 0x400, 0x35B8, 0, kBase + 0x700, kBase + 0x100);
    // 同名两类：0x62 与 0x3EC（真实 client.dll 里就存在这种歧义）。
    PutDescriptor(image, 0x440, 0x62, 0, 0, kBase + 0x140);
    PutDescriptor(image, 0x480, 0x3EC, 1, kBase + 0x720, kBase + 0x140);
    // 合法描述符 + 两条干扰项（flags 离谱 / offset 超范围），后者必须被拒。
    PutDescriptor(image, 0x4C0, 0x1924, 0, 0, kBase + 0x180);
    PutDescriptor(image, 0x500, 0x9999, 0x99, 0, kBase + 0x180);
    PutDescriptor(image, 0x540, 0x900000, 0, 0, kBase + 0x180);

    return image;
}
} // namespace

int main()
{
    // ---- 1. 单字段解析 ----
    const std::vector<uint8_t> image = BuildImage();
    uint32_t offset = 0;
    if (!feel::schema::FindField(image.data(), image.size(), kBase, "m_angEyeAngles", offset)) return 1;
    if (offset != 0x35B8) return 2;

    offset = 0;
    if (feel::schema::FindField(image.data(), image.size(), kBase, "m_notAField", offset)) return 3;

    // ---- 2. 多类同名字段：没有基准时放弃，有基准时按基准消歧 ----
    feel::schema::FieldOffsets out{};
    const int bare = feel::schema::FindFields(image.data(), image.size(), kBase, out, nullptr);
    if (bare != 2) return 4;                       // 只有 eyeAngles + clip
    if (out.eyeAngles != 0x35B8 || out.clip != 0x1924) return 5;
    if (out.flags != 0) return 6;                   // 歧义字段保持未解析

    feel::schema::FieldOffsets baseline{};
    baseline.flags = 0x3EC;
    feel::schema::FieldOffsets withBase{};
    const int guided = feel::schema::FindFields(image.data(), image.size(), kBase, withBase, &baseline);
    if (guided != 3) return 7;
    if (withBase.flags != 0x3EC) return 8;

    // 基准也不在候选里 -> 仍然是歧义，必须放弃。
    baseline.flags = 0x100;
    feel::schema::FieldOffsets wrongBase{};
    if (feel::schema::FindFields(image.data(), image.size(), kBase, wrongBase, &baseline) != 2) return 9;
    if (wrongBase.flags != 0) return 10;

    // ---- 3. 真机已知的坑：同名不同类不许被当成唯一命中 ----
    // 在镜像里再造一组同名但 offset 不同的描述符，模拟「另一个类也有同名字段」。
    std::vector<uint8_t> ambiguous = image;
    PutCStr(ambiguous, 0x200, "m_pWeaponServices");
    PutDescriptor(ambiguous, 0x600, 0x100, 0, 0, kBase + 0x200);   // 文件 schema 的值
    PutDescriptor(ambiguous, 0x640, 0x120, 0, 0, kBase + 0x200);   // 运行期镜像里的错误值
    uint32_t services = 0;
    if (feel::schema::FindField(ambiguous.data(), ambiguous.size(), kBase, "m_pWeaponServices",
                                services))
        return 11;                                                  // 两个候选 -> 必须拒绝

    feel::schema::FieldOffsets servicesBase{};
    servicesBase.weaponServices = 0x12F0;
    feel::schema::FieldOffsets servicesOut{};
    feel::schema::FindFields(ambiguous.data(), ambiguous.size(), kBase, servicesOut, &servicesBase);
    if (servicesOut.weaponServices != 0) return 12;                 // 基准不在候选里 -> 放弃

    std::puts("PASS: schema descriptor offsets (unique/ambiguous/baseline/rejects/class-collision)");
    return 0;
}