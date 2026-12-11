#pragma once

// schema_offsets.h —— 从运行中的 client.dll 自带的 schema 描述符里解析字段偏移，
// 以及从引擎自己的 entity 解析器里读出两个全局 RVA。
//
// 为什么不再写死偏移：
//   m_angEyeAngles / m_bInReload 这类偏移由结构体布局决定，每次 CS2 更新都会变。
//   实测 0x6AE91E98 -> 0x6B171503 之间就只有这两个字段漂移，但下一次可能是别的字段。
//   写死等价于每次更新都要人工重扫一遍，且旧 RVA 在新 build 上跑等于读错字段。
//
// schema 描述符（Source 2，客户端也用它做网络序列化）就在 .data 里，每条 0x20 字节：
//   +0x00 int32  offset
//   +0x04 int32  flags
//   +0x08 type*  (0 或模块内指针)
//   +0x10 name*  (指向 .rdata 里的字段名)
//   +0x18 metadata qword
// 于是「字段名 -> 指向它的 qword（即 name*） -> 描述符基址」是一条自证链：
// 名字必须逐字节对上、offset 落在合理区间、flags 很小、type 为空或在模块内。
// 四个条件同时成立才采信；出现多个同样合法的候选就放弃（宁可不跑，也不猜）。
//
// 本模块是纯函数：只读一块内存，不依赖 Windows，可离线断言。

#include <cstddef>
#include <cstdint>

namespace feel::schema
{
struct FieldOffsets
{
    uint32_t lifeState = 0;
    uint32_t flags = 0;
    uint32_t velocity = 0;
    uint32_t eyeAngles = 0;
    uint32_t weaponServices = 0;
    uint32_t activeWeapon = 0;
    uint32_t attributeManager = 0; // m_AttributeManager
    uint32_t item = 0;             // m_Item
    uint32_t itemDefinitionIndex = 0;

    uint32_t clip = 0;
    uint32_t inReload = 0;

    // m_iItemDefinitionIndex 实际路径是 pawn->m_AttributeManager->m_Item->m_iItemDefinitionIndex
    uint32_t ItemDefIndex() const { return attributeManager + item + itemDefinitionIndex; }

    bool Complete() const;
};

// 在「已加载镜像」里按字段名解析单个 offset。
// image 指向镜像基址，size = SizeOfImage，imageBase = 加载基址。
bool FindField(const uint8_t* image, size_t size, uintptr_t imageBase, const char* name,
               uint32_t& outOffset);

// 解析全部字段；out 里解析失败的字段保持原值。
// 返回成功解析的字段数（0..11）。
// baseline 非空时，用作「多类同名字段」的消歧基准（例如 m_fFlags 在多个类里都有），
// 只有候选里存在与基准相同的 offset 才采信，否则放弃该字段。
//
// 注意：schema 只用于「字段偏移」的交叉检查与未知 build 的初值。
// 名字相同不代表类相同——实测运行期镜像里的 m_pWeaponServices 解析出 0x120，
// 而真机布局是 0x12F0。已验证的 build 一律以 kProfiles 为准。
int FindFields(const uint8_t* image, size_t size, uintptr_t imageBase, FieldOffsets& out,
               const FieldOffsets* baseline = nullptr);
} // namespace feel::schema