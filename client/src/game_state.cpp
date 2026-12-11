#define NOMINMAX
#include "game_state.h"

#include "log.h"
#include "mem.h"
#include "schema_offsets.h"

#include <windows.h>
#include <algorithm>
#include <cmath>
#include <cstring>
#include <vector>

namespace feel
{
namespace
{
// 已验证过的 build。表里的值只作「兜底 + 消歧基准」：
//   * 全局 RVA 由 schema_offsets 的签名扫描从引擎自己的 handle 解析器里读出来，优先采用；
//   * 字段偏移优先从镜像自带的 schema 描述符解析，解析不到的字段才回退到这张表。
// 新增 build 时通常不必手填：签名与 schema 都能自己找到；两者都失效时才需要人工重扫。
// 某个 build 上「已知不可信」的字段位。不可信 ≠ 不可用：
// 该字段会被跳过或被等价量替代（例如用 |vz| 判落地），而不是让每一帧都失败。
enum : uint32_t
{
    kUntrustLifeState = 1u << 0,
    kUntrustFlags = 1u << 1,
    kUntrustInReload = 1u << 2,
};

struct BuildProfile
{
    uint32_t timestamp;
    size_t imageSize;
    uintptr_t pawnHandleRva;
    uintptr_t entitySystemRva;
    uint32_t untrusted;
    schema::FieldOffsets fields;
};

constexpr BuildProfile kProfiles[] = {
    // 2026-11-02：最初验证的 build（全部字段可信）
    { 0x6AE91E98u, 0x29A2000u, 0x223CA50u, 0x2373BF0u, 0u,
      { 0x350, 0x3EC, 0x3F4, 0x3588, 0x100, 0x48, 0x1288, 0x48, 0x1B8, 0x1924, 0x1A38 } },
    // 2026-12-07：真机验证（de_dust2 离线对局）。这一版客户端 pawn 布局与 schema 表差别很大，
    // 下列值全部由运行期自证/差分得到：
    //   本地 pawn handle 全局 0x223CA50->0x2233820（对局里读到的正是本地 pawn 的 handle，
    //     相邻 getter 同时读它与 entity 全局；0x224E450 在同样对局里恒为 0xFFFFFFFF）；
    //   entity system 0x2373BF0->0x2368860（RTTI 枚举验证）；
    //   eyeAngles 0x13A8（注入 +300px 鼠标位移后 yaw 精确变化 -8.25°，roll 恒 0）；
    //   velocity 0x3F4（按住 W 后三元组 0 -> (0,17,-239)）；
    //   m_pWeaponServices 0x12F0（RTTI 扫出 CCSPlayer_WeaponServices；schema 的 0x100/0x120 都错）；
    //   m_hActiveWeapon 0x60（按 3/2 切刀/切枪时只有它变化）；
    //   m_iItemDefinitionIndex 0x149A（HKP2000=61、Knife=42）；
    //   m_iClip1 0x1928（HKP2000=12、Knife=-1）；
    //   m_fFlags 0x3C0（站立 0x7 → 起跳瞬间 0x0，bit0=FL_ONGROUND 语义吻合；
    //     旧的 0x3EC 读到的是 0xFFFFFFFF 垃圾值，已作废）；
    // lifeState / inReload 仍没找到可信偏移 -> 标记为不可信，由等价量替代
    // （存活判定不再依赖 lifeState；弹匣变化判开火），而不是每帧丢弃。
    { 0x6B171503u, 0x2996000u, 0x2233820u, 0x2368860u,
      kUntrustLifeState | kUntrustInReload,
      { 0x350, 0x3C0, 0x3F4, 0x13A8, 0x12F0, 0x60, 0u, 0u, 0x149A, 0x1928, 0x1A78 } },
};

constexpr uint32_t kNoWeapon = 0xFFFFFFFFu;
constexpr uintptr_t kMaxUserPointer = 0x7FFFFFFFFFFFULL;
// 一个 pawn 对象的前 0x2000 字节足够覆盖所有 *Services 指针槽（实测 0x12F0 一带）。
constexpr size_t kPawnScanBytes = 0x2000;

ModuleInfo g_client{};
bool g_ready = false;
uintptr_t g_pawn = 0;
uint32_t g_weapon = kNoWeapon;
int32_t g_clip = 0;

uintptr_t g_pawnHandleRva = 0;
uintptr_t g_entitySystemRva = 0;
schema::FieldOffsets g_offsets{};
// 武器服务对象的偏移由 RTTI 在运行期自证得到（见 FindWeaponServices），
// 比任何写死值或 schema 猜测都可靠；只在扫描失败时才回退到表里的值。
uintptr_t g_servicesOffset = 0;
// 表里的 handle RVA 是否已经过运行期验证（进图拿到 pawn 之后才能验）。
int g_pawnGlobalState = 0; // 0=未验证 1=已验证 2=已失效
int g_badPawnClass = 0;    // 连续几次类名不符（抵御瞬时读失败）
bool g_allowUnverified = false;
uint32_t g_untrustedFields = 0; // 当前 build 上已知不可信的字段位（见 kUntrust*）
bool g_loggedFirstState = false;

void ResetWeaponTracking()
{
    g_weapon = kNoWeapon;
    g_clip = 0;
}

const BuildProfile* FindProfile(uint32_t timestamp, size_t size)
{
    for (const auto& profile : kProfiles)
    {
        if (profile.timestamp == timestamp && profile.imageSize == size) return &profile;
    }
    return nullptr;
}

bool ReadHeaders(const ModuleInfo& client, uint32_t& timestamp, uint32_t& imageSize)
{
    const auto* base = reinterpret_cast<const uint8_t*>(client.base);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return false;

    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(base + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return false;

    timestamp = nt->FileHeader.TimeDateStamp;
    imageSize = nt->OptionalHeader.SizeOfImage;
    return true;
}

// 前向声明：RTTI/服务发现要用到下面定义的 ReadAt。
template <typename T>
bool ReadAt(uintptr_t address, T& value);

// 读 MSVC RTTI 类名：vtable[-1] -> CompleteObjectLocator -> TypeDescriptor -> 内联名字。
// 名字形如 ".?AVC_CSPlayerPawn@@"，剥掉修饰后得到 "C_CSPlayerPawn"。
bool ClassNameOfObject(uintptr_t object, char* out, size_t capacity)
{
    out[0] = 0;
    uintptr_t vtable = 0;
    if (!ReadAt(object, vtable) || !vtable) return false;

    uintptr_t locator = 0;
    if (!ReadAt(vtable - sizeof(void*), locator) || !locator) return false;

    uint32_t typeRva = 0;
    if (!ReadAt(locator + 0xC, typeRva)) return false;

    const uintptr_t descriptor = g_client.base + typeRva;
    if (descriptor < g_client.base || descriptor >= g_client.base + g_client.size) return false;

    char raw[128]{};
    if (!SafeRead(reinterpret_cast<const void*>(descriptor + 0x10), raw, sizeof(raw) - 1)) return false;

    const char* name = raw;
    if (std::strncmp(name, ".?AV", 4) == 0) name += 4;
    size_t length = 0;
    while (length + 1 < capacity && name[length] && name[length] != '@' &&
           static_cast<unsigned char>(name[length]) >= 0x20)
        ++length;
    std::memcpy(out, name, length);
    out[length] = 0;
    return length > 0;
}

bool ClassNameContains(uintptr_t object, const char* needle)
{
    char name[96]{};
    if (!ClassNameOfObject(object, name, sizeof(name))) return false;
    return std::strstr(name, needle) != nullptr;
}

// 从 pawn 的指针槽里按类名找武器服务对象，偏移不写死。
// 实测：文件 schema 说 0x100、运行期 schema 解析说 0x120，而真实布局是 0x12F0——
// 只有「指过去、类名对得上」这条自证链才靠得住。
bool FindWeaponServices(uintptr_t pawn, uintptr_t& outServices)
{
    outServices = 0;
    if (!pawn) return false;

    if (g_servicesOffset)
    {
        uintptr_t cached = 0;
        if (ReadAt(pawn + g_servicesOffset, cached) && cached >= 0x10000 &&
            cached < kMaxUserPointer && (cached & 7) == 0 &&
            ClassNameContains(cached, "WeaponServices"))
        {
            outServices = cached;
            return true;
        }
        g_servicesOffset = 0; // 缓存失效（换 build / 偏移读错），重新扫
    }

    std::vector<uint8_t> buffer(kPawnScanBytes);
    if (!SafeRead(reinterpret_cast<const void*>(pawn), buffer.data(), buffer.size())) return false;

    for (size_t offset = 0; offset + sizeof(uintptr_t) <= buffer.size(); offset += sizeof(uintptr_t))
    {
        uintptr_t value = 0;
        std::memcpy(&value, buffer.data() + offset, sizeof(value));
        if (value < 0x10000 || value >= kMaxUserPointer || (value & 7) != 0) continue;
        if (!ClassNameContains(value, "WeaponServices")) continue;
        g_servicesOffset = offset;
        outServices = value;
        Log("[state] 武器服务对象自证成功：pawn+0x%zX", offset);
        return true;
    }
    return false;
}

// handle -> entity。抄的是 client.dll 里本地 pawn 解析函数的结构：
//   index = handle & 0x7FFF; chunk = entitySystem[index >> 9];
//   entry = chunk + (index & 0x1FF) * 0x70; 校验 entry+0x10 == handle 后再取实体指针。
bool ResolveEntity(uint32_t handle, uintptr_t& out)
{
    out = 0;
    if (handle == 0 || handle == 0xFFFFFFFFu || handle == 0xFFFFFFFEu) return false;
    if (!g_entitySystemRva) return false;

    void* system = nullptr;
    if (!SafeRead(reinterpret_cast<const void*>(g_client.base + g_entitySystemRva), &system,
                  sizeof(system)) ||
        !system)
        return false;

    const uint32_t index = handle & 0x7FFFu;
    void* chunk = nullptr;
    if (!SafeRead(reinterpret_cast<const uint8_t*>(system) +
                      static_cast<size_t>(index >> 9) * sizeof(void*),
                  &chunk, sizeof(chunk)) ||
        !chunk)
        return false;

    const uintptr_t entry = reinterpret_cast<uintptr_t>(chunk) +
                            static_cast<uintptr_t>(index & 0x1FFu) * 0x70u;

    uint32_t stored = 0;
    if (!SafeRead(reinterpret_cast<const void*>(entry + 0x10), &stored, sizeof(stored)) ||
        stored != handle)
        return false;

    void* entity = nullptr;
    if (!SafeRead(reinterpret_cast<const void*>(entry), &entity, sizeof(entity)) || !entity)
        return false;

    out = reinterpret_cast<uintptr_t>(entity);
    return true;
}

template <typename T>
bool ReadAt(uintptr_t address, T& value)
{
    return SafeRead(reinterpret_cast<const void*>(address), &value, sizeof(T));
}

// 初始化时对两个全局做一次「形状检查」，把「RVA 已经漂移」尽早暴露出来，
// 而不是等读出一堆脏数据再靠 heuristics 拦。
//   0 = 正常（handle 能解析出玩家 pawn）  1 = 尚未可知（菜单/未进图）  2 = 明显错误
int ValidateGlobals()
{
    if (!g_pawnHandleRva || !g_entitySystemRva) return 2;

    void* system = nullptr;
    if (!SafeRead(reinterpret_cast<const void*>(g_client.base + g_entitySystemRva), &system,
                  sizeof(system)))
        return 2;

    if (system)
    {
        const uintptr_t value = reinterpret_cast<uintptr_t>(system);
        if (value < 0x10000 || value > kMaxUserPointer || (value & 7) != 0) return 2;
    }

    uint32_t handle = 0;
    if (!SafeRead(reinterpret_cast<const void*>(g_client.base + g_pawnHandleRva), &handle,
                  sizeof(handle)))
        return 2;

    // 无效 handle 是正常状态（菜单、死亡、未进图）。
    if (handle == 0xFFFFFFFFu || handle == 0) return system ? 1 : 0;

    uintptr_t pawn = 0;
    if (!ResolveEntity(handle, pawn)) return 1;

    // 决定性判据：解析出来的必须真的是玩家 pawn。
    // 「能解析成某个实体」并不够——指错全局时同样可能解析出一个别的东西。
    char name[96]{};
    if (!ClassNameOfObject(pawn, name, sizeof(name))) return 1;
    return std::strstr(name, "PlayerPawn") ? 0 : 2;
}
} // namespace

const schema::FieldOffsets& GameStateOffsets() { return g_offsets; }

bool GameStateInit(const ModuleInfo& client, bool allowUnverifiedBuild)
{
    GameStateShutdown();
    g_allowUnverified = allowUnverifiedBuild;

    if (!client)
    {
        Log("本地状态不可用：client.dll 未加载");
        return false;
    }

    uint32_t timestamp = 0;
    uint32_t headerImageSize = 0;
    if (!ReadHeaders(client, timestamp, headerImageSize))
    {
        Log("本地状态不可用：client.dll PE 头损坏");
        return false;
    }

    const BuildProfile* profile = FindProfile(timestamp, client.size);

    // 1) 字段偏移。
    //    已验证的 build：以表为准（表里的值是逐字段在真机上核过的）。
    //    schema 仍然跑一遍，但只当交叉检查：实测它会把武器服务对象解析到 0x120，
    //    而真机布局是 0x12F0 —— 名字相同不代表类相同，schema 不能当权威。
    //    未验证的 build：schema 是唯一线索，配合运行期自证使用。
    schema::FieldOffsets fields{};
    schema::FieldOffsets schemaFields{};
    if (profile) fields = profile->fields;

    const auto* image = reinterpret_cast<const uint8_t*>(client.base);
    const int resolved = schema::FindFields(image, client.size, client.base, schemaFields,
                                            profile ? &profile->fields : nullptr);

    if (!profile)
    {
        fields = schemaFields;
    }
    else
    {
        struct FieldCheck
        {
            const char* name;
            uint32_t table;
            uint32_t schema;
        };
        const FieldCheck checks[] = {
            { "m_lifeState", fields.lifeState, schemaFields.lifeState },
            { "m_fFlags", fields.flags, schemaFields.flags },
            { "m_vecAbsVelocity", fields.velocity, schemaFields.velocity },
            { "m_angEyeAngles", fields.eyeAngles, schemaFields.eyeAngles },
            { "m_iClip1", fields.clip, schemaFields.clip },
            { "m_bInReload", fields.inReload, schemaFields.inReload },
        };
        for (const auto& check : checks)
        {
            if (check.schema && check.schema != check.table)
            {
                Log("[state] schema 与已验证表不一致：%s schema=0x%X 表=0x%X -> 用表",
                    check.name, check.schema, check.table);
            }
        }
    }

    // 2) 两个全局：只信 build 表里验证过的值。
    //    「从机器码签名里读出来」曾试过一版，会被寄存器分配带偏（实测选中了另一个子系统
    //    的同类解析器，指到一个在对局里恒为 0xFFFFFFFF 的全局）。两个全局都改成
    //    「表里的值 + 运行期自证」：handle 必须能解析出类名是玩家 pawn 的实体。
    uintptr_t handleRva = profile ? profile->pawnHandleRva : 0;
    uintptr_t entityRva = profile ? profile->entitySystemRva : 0;

    g_offsets = fields;
    g_pawnHandleRva = handleRva;
    g_entitySystemRva = entityRva;
    g_untrustedFields = profile ? profile->untrusted : 0;

    const bool known = profile != nullptr;
    const bool globalsOk = handleRva && entityRva;
    const bool fieldsOk = fields.Complete();

    if (known)
    {
        Log("本地全局取自 build 表：handle @0x%zX，entity system @0x%zX", handleRva, entityRva);
        if (resolved < 11)
            Log("schema 解析了 %d/11 个字段，其余采用 build 表的已验证值", resolved);
        else
            Log("schema 解析了全部 11 个字段（与表一致；eyeAngles=0x%X，inReload=0x%X）",
                fields.eyeAngles, fields.inReload);
    }
    else
    {
        Log("未验证的 build：0x%08X / 0x%zX", timestamp, static_cast<size_t>(headerImageSize));
        Log("schema 解析结果：%d/11 字段（eyeAngles=0x%X inReload=0x%X itemDef=0x%X）", resolved,
            fields.eyeAngles, fields.inReload, fields.ItemDefIndex());

        if (!globalsOk || !fieldsOk)
        {
            if (!allowUnverifiedBuild)
            {
                Log("这个 build 的两个全局 RVA 未知（schema 查不到全局）。"
                    "请跑 client\\build\\schema-probe.exe 并按 VERSION_UPDATE_REQUIRED.md "
                    "把这一行补进 kProfiles；急用可写 allow_unverified_build=1（不推荐）");
                GameStateShutdown();
                return false;
            }
            Log("警告：allow_unverified_build=1，全局 RVA 未知仍强行启用；数值异常请立即关闭");
        }
        else
        {
            Log("警告：这是未验证的 build（不在 kProfiles 里），全局 RVA 来自 schema 推断；"
                "运行期会用类名自证，一旦不符立即停用");
        }
    }

    g_client = client;
    g_ready = true;

    Log("本地状态就绪：pawn handle @0x%llX，entity system @0x%llX；"
        "lifeState=0x%X flags=0x%X velocity=0x%X eyeAngles=0x%X weaponServices=0x%X "
        "activeWeapon=0x%X itemDef=0x%X clip=0x%X inReload=0x%X",
        static_cast<unsigned long long>(client.base + g_pawnHandleRva),
        static_cast<unsigned long long>(client.base + g_entitySystemRva), g_offsets.lifeState,
        g_offsets.flags, g_offsets.velocity, g_offsets.eyeAngles, g_offsets.weaponServices,
        g_offsets.activeWeapon, g_offsets.ItemDefIndex(), g_offsets.clip, g_offsets.inReload);

    const int shape = ValidateGlobals();
    if (shape == 2)
    {
        if (!allowUnverifiedBuild)
        {
            Log("本地全局形状校验失败（entity/pawn 指针不可信）-> 停用本地状态，避免读脏数据");
            GameStateShutdown();
            return false;
        }
        Log("警告：本地全局形状校验失败，但 allow_unverified_build=1，继续运行");
    }
    else if (shape == 1)
    {
        Log("本地全局形状：当前还没有有效 pawn（菜单/未进图），进图后再确认");
    }
    return true;
}

uintptr_t GameStatePawn() { return g_ready ? g_pawn : 0; }

void GameStateShutdown()
{
    g_client = {};
    g_ready = false;
    g_pawn = 0;
    g_pawnHandleRva = 0;
    g_entitySystemRva = 0;
    g_offsets = {};
    g_servicesOffset = 0;
    g_pawnGlobalState = 0;
    g_badPawnClass = 0;
    g_allowUnverified = false;
    ResetWeaponTracking();
}

bool GameStateRead(LocalGameState& out)
{
    out = LocalGameState{};
    if (!g_ready || !g_pawnHandleRva) return false;

    uint32_t pawnHandle = 0;
    if (!ReadAt(g_client.base + g_pawnHandleRva, pawnHandle)) return false;

    uintptr_t pawn = 0;
    if (!ResolveEntity(pawnHandle, pawn)) return false;

    if (pawn != g_pawn)
    {
        // 换 pawn 时做一次类名自证：指错全局也能「解析成功」，只有类名能拆穿。
        char className[96]{};
        if (ClassNameOfObject(pawn, className, sizeof(className)) &&
            !std::strstr(className, "PlayerPawn"))
        {
            if (++g_badPawnClass >= 3)
            {
                Log("[state] 本地 pawn 解析出的类名是 \"%s\"，不是玩家 pawn；"
                    "handle RVA 可能已漂移 -> 停用本地状态",
                    className);
                g_pawnGlobalState = 2;
                if (!g_allowUnverified) g_ready = false;
                return false;
            }
        }
        else
        {
            g_badPawnClass = 0;
            g_pawnGlobalState = 1;
        }
        g_pawn = pawn;
        ResetWeaponTracking();
    }

    // lifeState / flags 在部分 build 上找不到可信偏移（见 kUntrust*）。
    // 这种情况不能每帧 return false（那等于本地状态全废），而是完全跳过该字段、
    // 用等价量继续（存活不再依赖 lifeState；落地由 flags 或 |vz| 判）。
    const bool lifeTrusted = (g_untrustedFields & kUntrustLifeState) == 0;
    const bool flagsTrusted = (g_untrustedFields & kUntrustFlags) == 0;

    if (lifeTrusted)
    {
        uint8_t lifeState = 0;
        if (!ReadAt(pawn + g_offsets.lifeState, lifeState)) return false;
        // LifeState_t 的正常范围是 0..4；放宽到 8 以容忍版本差异，
        // 但 0xFF 这类值说明偏移已经不对了。
        if (lifeState > 8) return false;

        out.valid = true;
        if (lifeState != 0)
        {
            ResetWeaponTracking();
            return true;
        }
        out.alive = true;
    }
    else
    {
        // 没有可信 lifeState 时不能靠「读到什么就信什么」：只要还能解析出 pawn、
        // 且速度/朝向连续可读，就当作活着继续跑（死亡时 velocity 会归零、
        // 武器 handle 变为无效，后续逻辑自然停住）。
        out.valid = true;
        out.alive = true;
    }

    int32_t flags = 0;
    if (flagsTrusted)
    {
        if (!ReadAt(pawn + g_offsets.flags, flags)) return false;
        if (flags == -1) return false; // 0xFFFFFFFF：明显读到了未初始化/错误内存
        out.grounded = (flags & 1) != 0;
        out.ducking = (flags & 2) != 0;
        out.flags = flags;
    }

    float velocity[3]{};
    if (!ReadAt(pawn + g_offsets.velocity, velocity)) return false;
    if (!std::isfinite(velocity[0]) || !std::isfinite(velocity[1]) || !std::isfinite(velocity[2]))
        return false;
    if (std::fabs(velocity[0]) > 10000.0f || std::fabs(velocity[1]) > 10000.0f ||
        std::fabs(velocity[2]) > 10000.0f)
        return false;
    out.vx = velocity[0];
    out.vy = velocity[1];
    out.vz = velocity[2];

    // flags 不可信时用垂直速度当落地判据：站着/走动时 |vz| 很小，
    // 起跳/下落时明显非零。这个近似只影响相机 bob 的启停，不参与弹道。
    if (!flagsTrusted)
    {
        out.grounded = std::fabs(out.vz) < 5.0f;
        out.ducking = false;
    }

    float angles[3]{};
    if (!ReadAt(pawn + g_offsets.eyeAngles, angles)) return false;
    // pitch 必须在 [-90,90]；yaw 允许任意环绕，但拒绝离谱值。读到脏数据时
    // 宁可这一帧停用，也不要把 bobbing/切枪动画建立在错误朝向上。
    if (!std::isfinite(angles[0]) || !std::isfinite(angles[1]) ||
        angles[0] < -90.0f || angles[0] > 90.0f ||
        std::fabs(angles[1]) > 720.0f)
        return false;
    out.yaw = angles[1];

    out.speed = std::hypot(out.vx, out.vy);
    if (out.speed > 0.01f)
    {
        const float yawRad = out.yaw * 0.0174532925199433f;
        const float lateral = -std::sin(yawRad) * out.vx + std::cos(yawRad) * out.vy;
        out.strafe = std::clamp(lateral / out.speed, -1.0f, 1.0f);
    }

    // 武器服务对象用 RTTI 自证定位（偏移随 build 变，写死/schema 都可能错）。
    uintptr_t servicesAddress = 0;
    if (!FindWeaponServices(pawn, servicesAddress))
    {
        // 扫描失败时退回表里的偏移，但仍要求指针形状合法。
        void* fallback = nullptr;
        if (!ReadAt(pawn + g_offsets.weaponServices, fallback) || !fallback) return true;
        servicesAddress = reinterpret_cast<uintptr_t>(fallback);
        if (servicesAddress < 0x10000 || servicesAddress >= kMaxUserPointer ||
            (servicesAddress & 0x7) != 0)
            return false;
    }

    uint32_t weaponHandle = 0;
    if (!ReadAt(servicesAddress + g_offsets.activeWeapon, weaponHandle))
        return true;
    out.weaponHandle = weaponHandle;

    // 换枪过程中 handle 可能短暂解析不到；保留上一个有效 handle 当基线，
    // 这样新枪出现时 weaponChanged 仍然成立（短暂无效不会吞掉切枪动画）。
    uintptr_t weapon = 0;
    if (!ResolveEntity(weaponHandle, weapon)) return true;

    uint16_t itemDefIndex = 0;
    if (!ReadAt(weapon + g_offsets.ItemDefIndex(), itemDefIndex)) return true;
    // CS2 的 item definition index 不会超过 2000；更大的值是读错了偏移。
    if (itemDefIndex <= 2000)
    {
        out.itemDefIndex = itemDefIndex;
        out.weapon = ClassifyWeapon(itemDefIndex);
    }

    int32_t clip = 0;
    const bool clipRead = ReadAt(weapon + g_offsets.clip, clip);
    const bool clipValid = clipRead && clip >= -1 && clip <= 10000;
    uint8_t inReload = 0;
    // inReload 不可信时不读（保持 0）：开火判定已有「弹匣下降」这条主路径，
    // 换弹只用来抑制误判，缺失不会产生假的 fired。
    if ((g_untrustedFields & kUntrustInReload) == 0)
    {
        ReadAt(weapon + g_offsets.inReload, inReload);
    }
    out.clip = clipValid ? clip : 0;
    out.inReload = inReload != 0;

    const uint32_t previousWeapon = g_weapon;
    if (previousWeapon == weaponHandle && clipValid)
    {
        out.clipDelta = g_clip - out.clip;
        if (WeaponClassShoots(out.weapon) && !out.inReload &&
            out.clipDelta >= 1 && out.clipDelta <= 3)
            out.fired = true;
    }
    else if (previousWeapon != weaponHandle && previousWeapon != kNoWeapon)
    {
        out.weaponChanged = true;
    }

    g_weapon = weaponHandle;
    if (clipValid)
    {
        g_clip = out.clip;
    }
    else if (previousWeapon != weaponHandle)
    {
        // 换枪时新弹匣还没读到：先把基线清零，避免下一次有效读数产生假 drop。
        g_clip = 0;
    }

    // 首次读到有效状态时打一条（只一次）：这是「本地直读真的通了」的唯一正面证据，
    // 之后出错有单独的错误日志，不需要每帧刷屏。
    if (!g_loggedFirstState)
    {
        g_loggedFirstState = true;
        Log("[state] 本地状态首次有效：speed=%.1f yaw=%.1f vz=%.1f weapon=%d itemDef=%u clip=%d "
            "grounded=%d%s",
            out.speed, out.yaw, out.vz, static_cast<int>(out.weapon), out.itemDefIndex, out.clip,
            out.grounded ? 1 : 0,
            g_untrustedFields ? "（本 build 有不可信字段，已用等价量替代）" : "");
    }
    return true;
}
} // namespace feel