#pragma once

// csgo_movement.h —— Source/CS:GO 移动模型的 C++ 版（与 movement/CsgoMovement.cs 逐条同构）。
//
// 为什么要两份实现：
//   C# 那份跑在服务端插件里，用于离线校验数值；
//   这份跑在 client.dll 里，用于
//     (a) 预测替换（hook ProcessMovement）
//     (b) 生成 / 修正 usercmd（服务器真正照做的那条路）
//   两份必须给出同样的数（0.55s 加速、37.1u 急停、57.0u 跳高、30u/s 空中增量），
//   所以 numbers 都进了 host/hook-test.cpp 的断言。
//
// 公式出处：D:\code\_research\gamemovement.cpp
//   Friction 1610 · AirAccelerate 1705 · Accelerate 1820 · WalkMove 1893
//   FullWalkMove 2023 · CheckJumpButton 2352 · gamemovement.h:104 GetAirSpeedCap()=30.f

#include <cstdint>

namespace feel::move
{
struct Vec3
{
    float x = 0;
    float y = 0;
    float z = 0;
};

float Dot(const Vec3& a, const Vec3& b);
float Length(const Vec3& a);
Vec3  Normalize(const Vec3& a);
Vec3  Horizontal(const Vec3& a);

// sv_* 默认值取 CS:GO（不是 SDK 2013 的 45u 跳跃）
struct Params
{
    float gravity = 800.0f;
    float accelerate = 5.5f;
    float airAccelerate = 12.0f;
    float airSpeedCap = 30.0f;
    float friction = 5.2f;
    float stopSpeed = 80.0f;
    float maxSpeed = 250.0f;
    float jumpImpulse = 301.993377f;
    float maxVelocity = 3500.0f;
    float surfaceFriction = 1.0f;
    bool  bunnyhop = false; // sv_enablebunnyhopping

    static Params Csgo() { return Params{}; }
};

struct Command
{
    float forward = 0;   // 世界坐标下的前向输入（单位与 maxSpeed 同量纲）
    float side = 0;
    float yawDeg = 0;    // 视角朝向（度，Z 轴向上、XY 平面可走）
    bool  jump = false;
};

struct State
{
    Vec3  position{};
    Vec3  velocity{};
    bool  onGround = true;
    bool  jumpHeld = false;
    bool  landed = false;
    float landSpeed = 0;
};

struct StepDebug
{
    float speedBefore = 0;
    float speedAfter = 0;
    bool  jumped = false;
    bool  frictionApplied = false;
};

// 一个 tick：StartGravity -> CheckJumpButton -> Friction -> Walk/AirMove -> FinishGravity
void StepTick(State& state, const Command& command, const Params& params, float dt,
              StepDebug* debug = nullptr);

// ---------------------------------------------------------------- usercmd 合成
//
// 关键事实：客户端算出来的速度，服务器不认；服务器只认 usercmd 里的
// forwardmove / sidemove / buttons。所以「改移动手感」唯一有效的客户端手段是
// 生成正确的输入，而不是改预测状态。下面几个函数就是干这个的。
struct FixInput
{
    float forward = 0;
    float side = 0;
};

// 让引擎的 wishdir 对齐到 wishYawDeg 指向的方向，wishspeed = min(wishSpeed, maxSpeed)。
FixInput WishInput(float viewYawDeg, float wishYawDeg, float wishSpeed, const Params& params);

// 反向抵消：把 wishdir 指到速度反方向、幅度拉满（counter-strafe）。
FixInput CounterStrafeInput(const State& state, float viewYawDeg, const Params& params);

// 空中拉速：wishdir 取「垂直于当前水平速度」的方向，thus dot(v, wishdir)≈0，
// 每个 tick 拿满 GetAirSpeedCap()=30 u/s 的增量（这就是 CS:GO 的空中急转机制）。
// side: +1 = 向右拉（D），-1 = 向左拉（A）
// gainOut: 预估本 tick 速度增量（u/s）
FixInput AirStrafeInput(const State& state, float viewYawDeg, int side, const Params& params,
                        float dt, float* gainOut = nullptr);

// 两个方向里哪个增量更大（速度矢量相对视角偏右时该按 A，反之按 D —— 和玩家直觉相反，
// 因为要「转视角 + 反向按键」才能叠速度）
int BestAirStrafeSide(const State& state, float viewYawDeg, const Params& params, float dt);

// ---------------------------------------------------------------- subtick 量化
//
// CS2 默认把输入按亚 tick 时间戳插值（subtick moves）；CS:GO 是「一个 tick 一个命令」。
// 想要 CS:GO 的量化手感，就把亚 tick 时间戳吸附到 tick 边界。
struct SubTickPolicy
{
    bool  perTickOnly = true;
    float tickInterval = 0.015625f; // 64 tick
};

float QuantizeSubTickTime(float timeInto, const SubTickPolicy& policy);

// ---------------------------------------------------------------- 后坐角
//
// CS:GO 的视觉后坐 = 服务器下发的 aimpunch，客户端按 flPunchDecay 指数回升。
// 这里给出可测的衰减模型，供 recoil_hook 使用。
struct Punch
{
    float pitch = 0;
    float yaw = 0;
};

Punch DecayPunch(Punch punch, float punchDecay, float dt);
Punch AddPunch(Punch punch, float dpitch, float dyaw);

} // namespace feel::move
