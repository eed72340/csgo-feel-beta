// schema-probe.cpp —— 离线适配工具：对磁盘上的 client.dll 静态跑一遍 schema 字段解析，
// 打印出这个 build 的 11 个字段偏移，用来和 kProfiles 里已验证的值对照。
//
// 用途：CS2 更新后先跑这个：
//   * 全部字段解析成功 -> 字段偏移大概率没变；
//   * 部分失败 / 数值与表不符 -> 以真机验证过的值为准（schema 只作参考，
//     实测会因「同名不同类」解析出错误偏移）。
// 两个全局（本地 pawn handle / entity system）不在 schema 里，必须按
// VERSION_UPDATE_REQUIRED.md 在真机上反查后写进 kProfiles。
// 只读文件，不注入、不启动游戏。

#include "../src/schema_offsets.h"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <vector>

namespace
{
uint16_t U16(const uint8_t* p) { uint16_t v; std::memcpy(&v, p, 2); return v; }
uint32_t U32(const uint8_t* p) { uint32_t v; std::memcpy(&v, p, 4); return v; }
uint64_t U64(const uint8_t* p) { uint64_t v; std::memcpy(&v, p, 8); return v; }

struct PeInfo
{
    uint32_t timestamp = 0;
    uint32_t imageSize = 0;
    uint64_t imageBase = 0;
    struct Section
    {
        char name[9]{};
        uint32_t va = 0;
        uint32_t vsize = 0;
        uint32_t rawPtr = 0;
        uint32_t rawSize = 0;
        uint32_t characteristics = 0;
    };
    std::vector<Section> sections;
};

bool ParsePe(const std::vector<uint8_t>& file, PeInfo& pe)
{
    if (file.size() < 0x200 || U16(file.data()) != 0x5A4D) return false;
    const uint32_t lfanew = U32(file.data() + 0x3C);
    if (lfanew + 0x108 > file.size() || U32(file.data() + lfanew) != 0x00004550) return false;

    const uint8_t* nt = file.data() + lfanew;
    pe.timestamp = U32(nt + 8);
    const uint16_t numSections = U16(nt + 6);
    const uint16_t optSize = U16(nt + 20);
    const uint8_t* opt = nt + 24;
    if (U16(opt) != 0x20B) return false; // PE32+
    pe.imageBase = U64(opt + 24);
    pe.imageSize = U32(opt + 56);

    const uint8_t* section = opt + optSize;
    for (uint16_t i = 0; i < numSections; ++i, section += 40)
    {
        PeInfo::Section s{};
        std::memcpy(s.name, section, 8);
        s.vsize = U32(section + 8);
        s.va = U32(section + 12);
        s.rawSize = U32(section + 16);
        s.rawPtr = U32(section + 20);
        s.characteristics = U32(section + 36);
        pe.sections.push_back(s);
    }
    return true;
}

} // namespace

int wmain(int argc, wchar_t** argv)
{
    if (argc < 2)
    {
        std::fputs("usage: schema-probe.exe <path to client.dll>\n", stderr);
        return 2;
    }

    FILE* fp = nullptr;
    if (_wfopen_s(&fp, argv[1], L"rb") || !fp)
    {
        std::fputs("cannot open file\n", stderr);
        return 2;
    }
    std::fseek(fp, 0, SEEK_END);
    const long long size = _ftelli64(fp);
    std::fseek(fp, 0, SEEK_SET);
    std::vector<uint8_t> file(static_cast<size_t>(size));
    if (std::fread(file.data(), 1, file.size(), fp) != file.size())
    {
        std::fclose(fp);
        return 2;
    }
    std::fclose(fp);

    PeInfo pe{};
    if (!ParsePe(file, pe))
    {
        std::fputs("not a PE32+ image\n", stderr);
        return 2;
    }

    std::printf("client.dll build 0x%08X  SizeOfImage 0x%X  ImageBase 0x%llX\n", pe.timestamp,
                pe.imageSize, static_cast<unsigned long long>(pe.imageBase));

    // 按内存布局摊平：描述符里存的是绝对 VA，所以必须用镜像基址 + RVA 还原。
    std::vector<uint8_t> image(pe.imageSize, 0);
    for (const auto& s : pe.sections)
    {
        if (!s.rawPtr || !s.rawSize) continue;
        const size_t copy = s.rawSize < s.vsize ? s.rawSize : s.vsize;
        if (s.va + copy > image.size()) continue;
        if (s.rawPtr + copy > file.size()) continue;
        std::memcpy(image.data() + s.va, file.data() + s.rawPtr, copy);
    }

    // 基准：已知 build 表里最新的一组，用于多类同名字段的消歧。
    feel::schema::FieldOffsets baseline{};
    baseline.lifeState = 0x350;
    baseline.flags = 0x3EC;
    baseline.velocity = 0x3F4;
    baseline.eyeAngles = 0x13A8;
    baseline.weaponServices = 0x12F0;
    baseline.activeWeapon = 0x60;
    // 这一版没有可用的组合路径：itemDef 直接给偏移。
    baseline.attributeManager = 0;
    baseline.item = 0;
    baseline.itemDefinitionIndex = 0x149A;
    baseline.clip = 0x1928;
    baseline.inReload = 0x1A78;

    feel::schema::FieldOffsets fields{};
    const auto t0 = std::chrono::steady_clock::now();
    const int resolved = feel::schema::FindFields(image.data(), image.size(), pe.imageBase, fields, &baseline);
    const auto t1 = std::chrono::steady_clock::now();

    std::printf("\n-- schema fields (%d/11 resolved, %lld ms) --\n", resolved,
                static_cast<long long>(std::chrono::duration_cast<std::chrono::milliseconds>(t1 - t0).count()));
    struct Row
    {
        const char* name;
        uint32_t value;
    };
    const Row rows[] = {
        { "m_lifeState", fields.lifeState },
        { "m_fFlags", fields.flags },
        { "m_vecAbsVelocity", fields.velocity },
        { "m_angEyeAngles", fields.eyeAngles },
        { "m_pWeaponServices", fields.weaponServices },
        { "m_hActiveWeapon", fields.activeWeapon },
        { "m_iItemDefinitionIndex", fields.ItemDefIndex() },
        { "m_iClip1", fields.clip },
        { "m_bInReload", fields.inReload },
    };
    for (const auto& row : rows)
    {
        std::printf("  %-24s 0x%-6X %s\n", row.name, row.value, row.value ? "" : "(unresolved)");
    }

    // 两个全局（本地 pawn handle / entity system）不在 schema 里，
    // 它们是「每个 build 在真机上验证一次、写进 kProfiles」的东西；
    // 运行期客户端还会用 RTTI 类名自证，指错会立即停用。
    std::printf("\n-- globals --\n");
    std::printf("  pawn handle / entity system 只能来自 game_state.cpp 的 kProfiles，"
                "或按 VERSION_UPDATE_REQUIRED.md 在真机上反查\n");

    const bool ok = resolved == 11;
    std::printf("\n%s\n", ok ? "OK: schema describes all 11 fields on this build "
                                "(compare with kProfiles: schema 与真机布局可能不一致)"
                             : "FAIL: schema resolution incomplete; check the fields above");
    return ok ? 0 : 1;
}