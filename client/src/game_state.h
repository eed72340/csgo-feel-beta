#pragma once

#include "schema_offsets.h"
#include "weapon_catalog.h"

#include <cstdint>

namespace feel
{
struct ModuleInfo;

// 一帧的本地玩家状态，全部从 client.dll 内存直读，不依赖服务端插件。
struct LocalGameState
{
    bool valid = false;      // 成功解析到本地 pawn；是否存活看 alive
    bool alive = false;
    bool grounded = false;
    bool ducking = false;    // FL_DUCKING(bit1)：相机 bob 标定要用它区分站/蹲
    uint32_t flags = 0;

    float vx = 0.0f;
    float vy = 0.0f;
    float vz = 0.0f;
    float yaw = 0.0f;        // 度
    float speed = 0.0f;      // 水平速度
    float strafe = 0.0f;     // -1..1，相对视角的横向速度占比

    uint32_t weaponHandle = 0xFFFFFFFFu;
    uint32_t itemDefIndex = 0;
    WeaponClass weapon = WeaponClass::Unknown;
    int32_t clip = 0;
    bool inReload = false;

    // 以下三个是相对上一帧的边沿事件，只在读取线程里使用。
    bool weaponChanged = false;
    int32_t clipDelta = 0;
    bool fired = false;
};

// 初始化本地状态层：从 kProfiles 取该 build 标定过的全局 RVA 与字段偏移
// （schema 只作交叉检查），并对两个全局做一次形状校验。
// 返回 false 表示这家 build 读不出可信数据。
// allowUnverifiedBuild 只在用户显式写 allow_unverified_build=1 时为 true：
// 自动解析不完整 / 形状校验失败时仍强行启用，但会打高优先级警告。
bool GameStateInit(const ModuleInfo& client, bool allowUnverifiedBuild = false);
void GameStateShutdown();
bool GameStateRead(LocalGameState& out);

// 当前 build 实际生效的 pawn/武器字段偏移。由 schema 自动解析，解析不到的字段
// 回退到已验证 build 表。其它模块不要再用写死的 offset。
const schema::FieldOffsets& GameStateOffsets();

// 最近一次解析到的本地 pawn 地址（0 = 未解析）。给需要按偏移直读 pawn 的模块用（aimpunch）。
uintptr_t GameStatePawn();
}
