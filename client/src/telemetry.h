#pragma once
#include <cstdint>
#include <cstddef>
namespace feel {
// 服务端每 tick 发布的完整快照。v2 在原来 40 字节预留区里补了动画参数；
// v3 追加 cl_bobup / cl_bob_params / cl_usenewbob；
// v4 再追加武器分类 / 标志 / 最近开火 tick / 主攻击冷却；
// v5 追加 deploy 剩余 / 射速 / 动画类名哈希 / 切换状态位，总长 192 字节。
// 老服务端只映射更短的长度时，客户端逐级退回并使用默认值。
#pragma pack(push, 8)
struct Telemetry {
    uint32_t magic, version, sequence, pid;
    uint64_t tick, steamId;
    float vx, vy, vz, yaw;
    uint32_t flags;
    int32_t alive, enabled, bob;
    float lower, lat, vert, cycle, shiftLeft, shiftRight;

    // ---- v2：手感动画（老服务端这里全是 0）
    float qieqiangAmount;   // 88 切枪下沉幅度
    float qieqiangTime;     // 92 回弹时长（秒）
    uint32_t animFlags;     // 96 kAnim* 位
    uint32_t fireSeq;       // 100 本机玩家真实开火次数
    uint32_t switchSeq;     // 104 本机玩家真实换枪次数
    float recoilScale;      // 108 viewmodel_recoil_scale
    float punchDecay;       // 112 view_punch_decay
    float punchPitch;       // 116 引擎真实后坐角 pitch（正 = 视角向下）
    float punchYaw;         // 120 引擎真实后坐角 yaw
    uint32_t punchFlags;    // 124 kPunchLive

    // ---- v3：cl_bob 全指令收尾（老服务端读不到这一段）
    float bobUp;            // 128 cl_bobup（0~1，0.5 对称）
    uint32_t bobFlags;      // 132 kBob* 位
    uint32_t reserved3;     // 136
    uint32_t reserved4;     // 140

    // ---- v4：武器上下文（老服务端读不到这一段）
    uint32_t weaponClass;   // 144 FeelWeaponClass
    uint32_t weaponFlags;   // 148 kWeapon* 位
    uint32_t fireTick;      // 152 最近一次真实开火的服务器 tick
    float nextAttackDt;     // 156 距下次主攻击的剩余秒数（>=0）

    // ---- v5：切换状态机上下文（老服务端读不到这一段）
    float deployRemaining;  // 160 deploy 锁剩余秒数（0 = 不在 deploy）
    float cycleTime;        // 164 该武器真实射速（秒/发）
    uint32_t animHash;      // 168 动画类名哈希（FNV-1a）
    uint32_t switchFlags;   // 172 kSwitch* 位
    uint32_t reserved5;     // 176
    uint32_t reserved6;     // 180
    uint32_t reserved7;     // 184
    uint32_t reserved8;     // 188
};
#pragma pack(pop)
static_assert(sizeof(Telemetry) == 192);
static_assert(offsetof(Telemetry, vx) == 32);
static_assert(offsetof(Telemetry, shiftRight) == 84);
static_assert(offsetof(Telemetry, qieqiangAmount) == 88);
static_assert(offsetof(Telemetry, switchSeq) == 104);
static_assert(offsetof(Telemetry, punchDecay) == 112);
static_assert(offsetof(Telemetry, punchFlags) == 124);
static_assert(offsetof(Telemetry, bobUp) == 128);
static_assert(offsetof(Telemetry, bobFlags) == 132);
static_assert(offsetof(Telemetry, weaponClass) == 144);
static_assert(offsetof(Telemetry, weaponFlags) == 148);
static_assert(offsetof(Telemetry, fireTick) == 152);
static_assert(offsetof(Telemetry, nextAttackDt) == 156);
static_assert(offsetof(Telemetry, deployRemaining) == 160);
static_assert(offsetof(Telemetry, cycleTime) == 164);
static_assert(offsetof(Telemetry, animHash) == 168);
static_assert(offsetof(Telemetry, switchFlags) == 172);

// animFlags 位定义，与服务端 FeelTelemetry.AnimFlags 一一对应。
constexpr uint32_t kAnimQieqiang = 1u << 0;
constexpr uint32_t kAnimShangyang = 1u << 1;
constexpr uint32_t kAnimViewmodelRecoil = 1u << 2;

// punchFlags 位定义：本帧服务端读到了引擎真实后坐角。
constexpr uint32_t kPunchLive = 1u << 0;

// bobFlags 位定义，与服务端 FeelTelemetry.BobFlags 一一对应。
constexpr uint32_t kBobParams = 1u << 0;   // cl_bob_params = 1：使用自定义参数
constexpr uint32_t kBobNewBob = 1u << 1;   // cl_usenewbob = 1

// weaponFlags 位定义，与服务端 FeelWeaponInfo.Flag* 一一对应。
constexpr uint32_t kWeaponAuto = 1u << 0;
constexpr uint32_t kWeaponBolt = 1u << 1;
constexpr uint32_t kWeaponShotgun = 1u << 2;
constexpr uint32_t kWeaponPistol = 1u << 3;
constexpr uint32_t kWeaponNoRecoil = 1u << 4;   // 刀 / 投掷物 / C4
constexpr uint32_t kWeaponHasNextAttack = 1u << 7;
constexpr uint32_t kWeaponEmpty = 1u << 8;
constexpr uint32_t kWeaponReloading = 1u << 9;

// switchFlags 位定义，与服务端 FeelWeaponInfo.Switch* 一一对应。
constexpr uint32_t kSwitchReloading = 1u << 0;
constexpr uint32_t kSwitchDeploying = 1u << 1;
constexpr uint32_t kSwitchHasDeployTiming = 1u << 2;
constexpr uint32_t kSwitchHasCycleTime = 1u << 3;

// Stale/missing telemetry is not replaced by guessed keyboard movement.
bool ReadTelemetry(Telemetry& value);
void CloseTelemetry();
}
