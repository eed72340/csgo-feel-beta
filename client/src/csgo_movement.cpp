#include "csgo_movement.h"

#include <cmath>

namespace feel::move
{
namespace
{
constexpr float kPi = 3.14159265358979323846f;

float Clamp(float value, float low, float high)
{
    return value < low ? low : (value > high ? high : value);
}

float DegToRad(float degrees) { return degrees * (kPi / 180.0f); }
float RadToDeg(float radians) { return radians * (180.0f / kPi); }

Vec3 ForwardOfYaw(float yawDeg)
{
    const float yaw = DegToRad(yawDeg);
    return Vec3{std::cos(yaw), std::sin(yaw), 0.0f};
}

// Source 左手系：正 side = 向左
Vec3 RightOfYaw(float yawDeg)
{
    const float yaw = DegToRad(yawDeg);
    return Vec3{std::sin(yaw), -std::cos(yaw), 0.0f};
}

// gamemovement.cpp:1610
void ApplyFriction(State& state, const Params& params, float dt, StepDebug* debug)
{
    Vec3& velocity = state.velocity;
    float speed = Length(velocity);
    if (speed < 0.1f)
    {
        velocity = Vec3{};
        if (debug)
        {
            debug->frictionApplied = true;
        }
        return;
    }

    const float control = speed < params.stopSpeed ? params.stopSpeed : speed;
    const float drop = control * params.friction * params.surfaceFriction * dt;
    float newSpeed = speed - drop;
    if (newSpeed < 0)
    {
        newSpeed = 0;
    }
    newSpeed /= speed;
    velocity.x *= newSpeed;
    velocity.y *= newSpeed;
    velocity.z *= newSpeed;
    if (debug)
    {
        debug->frictionApplied = true;
    }
}

// gamemovement.cpp:1820
void Accelerate(State& state, const Vec3& wishDir, float wishSpeed, const Params& params, float dt)
{
    if (wishSpeed <= 0.0f)
    {
        return;
    }
    const float currentSpeed = Dot(state.velocity, wishDir);
    const float addSpeed = wishSpeed - currentSpeed;
    if (addSpeed <= 0.0f)
    {
        return;
    }
    float accelSpeed = params.accelerate * dt * wishSpeed * params.surfaceFriction;
    if (accelSpeed > addSpeed)
    {
        accelSpeed = addSpeed;
    }
    state.velocity.x += wishDir.x * accelSpeed;
    state.velocity.y += wishDir.y * accelSpeed;
    state.velocity.z += wishDir.z * accelSpeed;
}

// gamemovement.cpp:1705
void AirAccelerate(State& state, const Vec3& wishDir, float wishSpeed, const Params& params, float dt)
{
    float wishSpeedCapped = wishSpeed < params.airSpeedCap ? wishSpeed : params.airSpeedCap;
    if (wishSpeedCapped <= 0.0f)
    {
        return;
    }
    const float currentSpeed = Dot(state.velocity, wishDir);
    const float addSpeed = wishSpeedCapped - currentSpeed;
    if (addSpeed <= 0.0f)
    {
        return;
    }
    // 注意：SDK 2013 这一行写的是 sv_accelerate；CS 分支（cs_gamemovement.cpp）用的是
    // sv_airaccelerate，这里取 CS 语义，否则空中拉速完全不是 CS:GO 那个量级。
    float accelSpeed = params.airAccelerate * wishSpeed * dt * params.surfaceFriction;
    if (accelSpeed > addSpeed)
    {
        accelSpeed = addSpeed;
    }
    state.velocity.x += wishDir.x * accelSpeed;
    state.velocity.y += wishDir.y * accelSpeed;
    state.velocity.z += wishDir.z * accelSpeed;
}

// gamemovement.cpp:1893
void WalkMove(State& state, const Vec3& wishDir, float wishSpeed, const Params& params, float dt)
{
    if (wishSpeed <= 0.0f)
    {
        // 仍然要经过 accelerate 的零输入分支，保持与引擎一致
    }
    state.velocity.z = 0.0f;
    Accelerate(state, wishDir, wishSpeed, params, dt);
    state.velocity.z = 0.0f;
    if (Length(state.velocity) < 1.0f)
    {
        state.velocity = Vec3{};
    }
}

// gamemovement.cpp:1751
void AirMove(State& state, const Vec3& wishDir, float wishSpeed, const Params& params, float dt)
{
    float capped = wishSpeed;
    if (capped > params.maxSpeed)
    {
        capped = params.maxSpeed;
    }
    AirAccelerate(state, wishDir, capped, params, dt);
}

bool TryJump(State& state, const Params& params)
{
    if (!state.onGround)
    {
        return false;
    }
    // sv_enablebunnyhopping 0 时，起跳瞬间把超速的水平速度裁到 maxSpeed（400 -> 250）。
    // 这是 CS:GO「连跳不能一直加速」的根源之一，必须在这里做，否则模型会给出错误结论。
    if (!params.bunnyhop)
    {
        Vec3 horizontal = Horizontal(state.velocity);
        const float speed = Length(horizontal);
        if (speed > params.maxSpeed)
        {
            const float scale = params.maxSpeed / speed;
            state.velocity.x *= scale;
            state.velocity.y *= scale;
        }
    }
    state.onGround = false;
    state.velocity.z = params.jumpImpulse;
    state.jumpHeld = true;
    return true;
}

void ClampVelocity(State& state, const Params& params)
{
    const float speed = Length(state.velocity);
    if (speed > params.maxVelocity && speed > 0.0f)
    {
        const float scale = params.maxVelocity / speed;
        state.velocity.x *= scale;
        state.velocity.y *= scale;
        state.velocity.z *= scale;
    }
}

Vec3 WishDirectionFromCommand(float yawDeg, float forward, float side)
{
    const Vec3 forwardAxis = ForwardOfYaw(yawDeg);
    const Vec3 rightAxis = RightOfYaw(yawDeg);
    Vec3 dir{forwardAxis.x * forward + rightAxis.x * side,
             forwardAxis.y * forward + rightAxis.y * side,
             0.0f};
    // Source 会先归一化输入，再乘 wishspeed
    const float length = std::sqrt(dir.x * dir.x + dir.y * dir.y);
    if (length > 0.0f)
    {
        dir.x /= length;
        dir.y /= length;
    }
    return dir;
}

} // namespace

float Dot(const Vec3& a, const Vec3& b) { return a.x * b.x + a.y * b.y + a.z * b.z; }

float Length(const Vec3& a) { return std::sqrt(Dot(a, a)); }

Vec3 Normalize(const Vec3& a)
{
    const float length = Length(a);
    if (length <= 0.0f)
    {
        return Vec3{};
    }
    return Vec3{a.x / length, a.y / length, a.z / length};
}

Vec3 Horizontal(const Vec3& a) { return Vec3{a.x, a.y, 0.0f}; }

void StepTick(State& state, const Command& command, const Params& params, float dt, StepDebug* debug)
{
    if (dt <= 0.0f)
    {
        return;
    }
    if (debug)
    {
        *debug = StepDebug{};
        debug->speedBefore = Length(state.velocity);
    }

    state.landed = false;

    // StartGravity：先加半 tick 重力
    if (!state.onGround)
    {
        state.velocity.z -= params.gravity * dt * 0.5f;
    }

    // CheckJumpButton：IN_JUMP 需要边沿；按住不放时只有 sv_enablebunnyhopping 才继续跳
    bool jumped = false;
    const bool wantJump = command.jump && (!state.jumpHeld || params.bunnyhop);
    if (wantJump && state.onGround)
    {
        jumped = TryJump(state, params);
    }
    if (debug)
    {
        debug->jumped = jumped;
    }
    state.jumpHeld = command.jump;

    // 地面上先清 z、后摩擦
    if (state.onGround)
    {
        state.velocity.z = 0.0f;
        ApplyFriction(state, params, dt, debug);
    }

    ClampVelocity(state, params);

    // 输入方向：forward/side 是 usercmd 原生的「速度单位」（CS 里最大 450），
    // 引擎用 wishspeed = min(|move|, maxspeed)，方向由 move 归一化得到。
    const float inputLength = std::sqrt(command.forward * command.forward + command.side * command.side);
    Vec3 wishDir = WishDirectionFromCommand(command.yawDeg, command.forward, command.side);
    float wishSpeed = inputLength;
    if (wishSpeed > params.maxSpeed)
    {
        wishSpeed = params.maxSpeed;
    }

    if (state.onGround)
    {
        WalkMove(state, wishDir, wishSpeed, params, dt);
    }
    else
    {
        AirMove(state, wishDir, wishSpeed, params, dt);
    }

    // CategorizePosition + FinishGravity
    state.position.x += state.velocity.x * dt;
    state.position.y += state.velocity.y * dt;
    state.position.z += state.velocity.z * dt;

    if (!state.onGround)
    {
        state.velocity.z -= params.gravity * dt * 0.5f;
    }

    if (state.position.z <= 0.0f)
    {
        if (!state.onGround)
        {
            state.landed = true;
            state.landSpeed = Length(state.velocity);
        }
        state.position.z = 0.0f;
        if (state.velocity.z < 0.0f)
        {
            state.velocity.z = 0.0f;
        }
        state.onGround = true;
    }
    else
    {
        state.onGround = false;
    }

    if (debug)
    {
        debug->speedAfter = Length(state.velocity);
    }
}

// ---------------------------------------------------------------- usercmd 合成

FixInput WishInput(float viewYawDeg, float wishYawDeg, float wishSpeed, const Params& params)
{
    const Vec3 wishDir = ForwardOfYaw(wishYawDeg);
    const Vec3 forwardAxis = ForwardOfYaw(viewYawDeg);
    const Vec3 rightAxis = RightOfYaw(viewYawDeg);

    float speed = wishSpeed;
    if (speed > params.maxSpeed)
    {
        speed = params.maxSpeed;
    }
    // 引擎取 |move| 当 wishspeed，所以这里直接给「长度 = speed 的向量在视角坐标系下的分量」
    FixInput input{};
    input.forward = Dot(wishDir, forwardAxis) * speed;
    input.side = Dot(wishDir, rightAxis) * speed;
    return input;
}

FixInput CounterStrafeInput(const State& state, float viewYawDeg, const Params& params)
{
    Vec3 velocity = Horizontal(state.velocity);
    const float speed = Length(velocity);
    if (speed < 1.0f)
    {
        return FixInput{};
    }
    velocity.x /= speed;
    velocity.y /= speed;

    const Vec3 forwardAxis = ForwardOfYaw(viewYawDeg);
    const Vec3 rightAxis = RightOfYaw(viewYawDeg);
    FixInput input{};
    // 反方向拉满：wishdir = -velocity
    input.forward = -Dot(velocity, forwardAxis) * params.maxSpeed;
    input.side = -Dot(velocity, rightAxis) * params.maxSpeed;
    return input;
}

FixInput AirStrafeInput(const State& state, float viewYawDeg, int side, const Params& params,
                        float dt, float* gainOut)
{
    Vec3 velocity = Horizontal(state.velocity);
    const float speed = Length(velocity);
    int direction = side >= 0 ? 1 : -1;

    Vec3 wishDir{};
    if (speed < 1.0f)
    {
        wishDir = ForwardOfYaw(viewYawDeg);
    }
    else
    {
        // 垂直于速度，并偏向按键方向
        wishDir = Vec3{velocity.x / speed, velocity.y / speed, 0.0f};
        const Vec3 perpendicular{direction * -wishDir.y, direction * wishDir.x, 0.0f};
        wishDir = perpendicular;
    }

    const Vec3 forwardAxis = ForwardOfYaw(viewYawDeg);
    const Vec3 rightAxis = RightOfYaw(viewYawDeg);
    FixInput input{};
    input.forward = Dot(wishDir, forwardAxis) * params.maxSpeed;
    input.side = Dot(wishDir, rightAxis) * params.maxSpeed;

    if (gainOut)
    {
        const float currentSpeed = Dot(velocity, wishDir);
        const float addSpeed = params.airSpeedCap - currentSpeed;
        float accelSpeed = params.airAccelerate * params.maxSpeed * dt;
        if (accelSpeed > addSpeed)
        {
            accelSpeed = addSpeed;
        }
        *gainOut = accelSpeed > 0.0f ? accelSpeed : 0.0f;
    }
    return input;
}

int BestAirStrafeSide(const State& state, float viewYawDeg, const Params& params, float dt)
{
    float gainRight = 0;
    float gainLeft = 0;
    AirStrafeInput(state, viewYawDeg, +1, params, dt, &gainRight);
    AirStrafeInput(state, viewYawDeg, -1, params, dt, &gainLeft);
    return gainRight >= gainLeft ? +1 : -1;
}

// ---------------------------------------------------------------- subtick

float QuantizeSubTickTime(float timeInto, const SubTickPolicy& policy)
{
    if (!policy.perTickOnly || policy.tickInterval <= 0.0f)
    {
        return timeInto;
    }
    const float tick = std::floor(timeInto / policy.tickInterval + 0.5f) * policy.tickInterval;
    return Clamp(tick, 0.0f, policy.tickInterval);
}

// ---------------------------------------------------------------- 后坐角

Punch DecayPunch(Punch punch, float punchDecay, float dt)
{
    if (punchDecay <= 0.0f)
    {
        return punch;
    }
    const float factor = std::exp(-punchDecay * dt);
    return Punch{punch.pitch * factor, punch.yaw * factor};
}

Punch AddPunch(Punch punch, float dpitch, float dyaw)
{
    return Punch{punch.pitch + dpitch, punch.yaw + dyaw};
}

} // namespace feel::move
