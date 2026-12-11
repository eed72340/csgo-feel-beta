// hook-test.cpp —— 离线验证 hook_engine + csgo_movement。
// 不需要 cs2.exe：vtable / call-site 用合成对象验证，移动模型直接跑数值断言。
#define NOMINMAX
#include <windows.h>
#include <cstdio>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <string>
#include <algorithm>
#include <atomic>
#include <chrono>
#include <thread>
#include <vector>

#include "../src/aimpunch.h"
#include "../src/anim_hook.h"
#include "../src/bone_pose.h"
#include "../src/camera_hook.h"
#include "../src/cmd_source.h"
#include "../src/engine_bob.h"
#include "../src/csgo_movement.h"
#include "../src/eye_offset.h"
#include "../src/frame_clock.h"
#include "../src/game_state.h"
#include "../src/hook_engine.h"
#include "../src/log.h"
#include "../src/math3d.h"
#include "../src/prediction_hook.h"
#include "../src/probe_scan.h"
#include "../src/recoil_hook.h"
#include "../src/sig_build.h"
#include "../src/usercmd_probe.h"
#include "../src/view_bob.h"
#include "../src/view_offset.h"
#include "../src/weapon_catalog.h"

using namespace feel;
using namespace feel::hook;

static int g_pass = 0;
static int g_fail = 0;

static void Check(bool ok, const char* name, const char* detail = "")
{
    if (ok)
    {
        ++g_pass;
        std::printf("  ok   %s %s\n", name, detail);
    }
    else
    {
        ++g_fail;
        std::printf("  FAIL %s %s\n", name, detail);
    }
}

static void CheckNear(float actual, float expected, float tolerance, const char* name)
{
    char buffer[128];
    std::snprintf(buffer, sizeof(buffer), "(got %.4f, want %.4f +-%.4f)", actual, expected, tolerance);
    Check(std::fabs(actual - expected) <= tolerance, name, buffer);
}

// ---------------------------------------------------------------- 合成对象

struct Fake
{
    virtual int Value() { return 1; }
    virtual int Second() { return 2; }
    virtual int Third() { return 3; }
};

static int FakeValue(Fake* self) { return self->Value(); }

static int g_hookCalls = 0;
static int HookedValue(Fake* self)
{
    ++g_hookCalls;
    return 100 + self->Second();
}

__declspec(noinline) static int TargetAdd(int a, int b)
{
    volatile int result = a + b;
    return result;
}

__declspec(noinline) static int CallerOne(int x)
{
    return TargetAdd(x, 7);
}

__declspec(noinline) static int DetourAdd(int a, int b)
{
    return TargetAdd(a, b) * 10;
}

static uintptr_t FindCallSiteTo(uintptr_t functionStart, uintptr_t target, size_t scan)
{
    for (size_t i = 0; i + 5 <= scan; ++i)
    {
        uint8_t opcode = 0;
        if (!Read(functionStart + i, opcode) || opcode != 0xE8)
        {
            continue;
        }
        if (ResolveRel32(functionStart + i + 1) == target)
        {
            return functionStart + i;
        }
    }
    return 0;
}

// ---------------------------------------------------------------- 测试

static void TestPattern()
{
    std::printf("[pattern]\n");
    auto pattern = Pattern::Parse("48 8B ?? E8");
    Check(pattern.Valid(), "parse ok");
    Check(pattern.Size() == 4, "size == 4");
    Check(pattern.mask[2] == 0 && pattern.mask[1] == 1, "wildcard mask");

    uint8_t buffer[8] = {0x48, 0x8B, 0x77, 0xE8, 0, 0, 0, 0};
    Check(pattern.MatchAt(buffer), "match with wildcard");

    buffer[2] = 0x00;
    Check(pattern.MatchAt(buffer), "wildcard accepts any byte");

    buffer[3] = 0xE9;
    Check(!pattern.MatchAt(buffer), "reject on literal mismatch");

    auto bad = Pattern::Parse("48 ZZ");
    Check(!bad.Valid(), "reject bad hex");
}

static void TestVmt()
{
    std::printf("[vmt]\n");
    Fake object;
    Fake* pointer = &object;
    Check(pointer->Value() == 1, "baseline virtual call");

    void** vptrSlot = reinterpret_cast<void**>(pointer);
    VmtHook hook;
    Status status = hook.Attach(vptrSlot, 0, reinterpret_cast<void*>(&HookedValue));
    Check(status == Status::Ok, "attach slot 0", StatusText(status));
    Check(pointer->Value() == 102, "hooked returns 100 + Second()");
    Check(g_hookCalls == 1, "detour invoked once");

    auto original = reinterpret_cast<int (*)(Fake*)>(hook.Original(0));
    Check(original && original(pointer) == 1, "original slot callable");
    Check(pointer->Second() == 2, "untouched slot still works");

    hook.Restore();
    Check(pointer->Value() == 1, "restore");
    Check(InstalledHookCount() == 0, "hook count back to zero");
}

static void TestVmtTable()
{
    std::printf("[vmt-table]\n");
    Fake object;
    Fake* pointer = &object;
    void** original = *reinterpret_cast<void***>(pointer);
    void* originalRtti = nullptr;
    Check(Read(reinterpret_cast<uintptr_t>(original) - sizeof(void*), originalRtti),
          "original RTTI locator readable");

    VmtTable table;
    Check(table.Attach(reinterpret_cast<void**>(pointer), 16) == Status::Ok, "attach table");
    void** copy = *reinterpret_cast<void***>(pointer);
    Check(copy != original, "vptr points to the copy");
    Check(table.Slots() >= 3, "copied at least 3 slots");
    Check(table.Original(0) != nullptr, "original slot 0 readable");

    void* copyRtti = nullptr;
    Check(Read(reinterpret_cast<uintptr_t>(copy) - sizeof(void*), copyRtti) &&
              copyRtti == originalRtti,
          "RTTI locator preserved at copy[-1]");

    table.SetSlot(0, reinterpret_cast<void*>(&HookedValue));
    Check(pointer->Value() == 102, "multi-slot detour works");
    Check(pointer->Second() == 2, "untouched slot still works");

    table.Restore();
    Check(*reinterpret_cast<void***>(pointer) == original, "vptr restored to the real vtable");
    Check(pointer->Value() == 1 && pointer->Second() == 2, "virtual calls work after restore");

    Check(table.Attach(reinterpret_cast<void**>(pointer), 16) == Status::Ok, "re-attach table");
    table.Restore();
    Check(*reinterpret_cast<void***>(pointer) == original, "second restore is exact");
}

static int g_stubCalls = 0;
static int g_stubId = -1;
static int g_stubOrder = 0;

static void OnTestStub(int id)
{
    ++g_stubCalls;
    g_stubId = id;
    if (g_stubOrder == 1)
    {
        g_stubOrder = 2;
    }
}

__declspec(noinline) static int Sum6(int a, int b, int c, int d, int e, int f)
{
    volatile int result = a + b + c + d + e + f;
    return result;
}

__declspec(noinline) static int OrderedCall(int value)
{
    g_stubOrder = 1;
    volatile int result = value * 2;
    return result;
}

__declspec(noinline) static double Scale2(double a, double b)
{
    volatile double result = a * b;
    return result;
}

static void TestCallbackStub()
{
    std::printf("[abi-stub]\n");

    g_stubCalls = 0;
    g_stubId = -1;
    void* stub = BuildCallThenCallbackStub(reinterpret_cast<void*>(&Sum6), &OnTestStub, 7);
    Check(stub != nullptr, "stub allocated");
    if (stub)
    {
        auto fn = reinterpret_cast<int (*)(int, int, int, int, int, int)>(stub);
        const int result = fn(1, 2, 3, 4, 5, 6);
        Check(result == 21, "stack args (5th/6th) survive the stub");
        Check(g_stubCalls == 1 && g_stubId == 7, "callback called once with the id");
        FreeExecutableStub(stub);
    }

    g_stubCalls = 0;
    g_stubOrder = 0;
    stub = BuildCallThenCallbackStub(reinterpret_cast<void*>(&OrderedCall), &OnTestStub, 3);
    Check(stub != nullptr, "ordering stub allocated");
    if (stub)
    {
        auto fn = reinterpret_cast<int (*)(int)>(stub);
        const int result = fn(21);
        Check(result == 42, "integer return value preserved");
        Check(g_stubOrder == 2, "callback runs after the original");
        FreeExecutableStub(stub);
    }

    g_stubCalls = 0;
    stub = BuildCallThenCallbackStub(reinterpret_cast<void*>(&Scale2), &OnTestStub, 9);
    Check(stub != nullptr, "float stub allocated");
    if (stub)
    {
        auto fn = reinterpret_cast<double (*)(double, double)>(stub);
        const double result = fn(1.5, 4.0);
        Check(std::fabs(result - 6.0) < 1e-9, "xmm args and return value preserved");
        Check(g_stubCalls == 1 && g_stubId == 9, "float callback invoked");
        FreeExecutableStub(stub);
    }
}

struct ProbeFake
{
    virtual int A() { return 11; }
    virtual int B() { return 22; }
    virtual int C() { return 33; }
    virtual int D() { return 44; }
};

static std::atomic<bool> g_probeStop{false};

static void ProbeWorker(ProbeFake* object)
{
    while (!g_probeStop.load(std::memory_order_relaxed))
    {
        volatile int a = object->A();
        volatile int b = object->B();
        volatile int c = object->C();
        volatile int d = object->D();
        (void)a;
        (void)b;
        (void)c;
        (void)d;
        frame::Advance();
        Sleep(1);
    }
}

static void TestProbeSlots()
{
    std::printf("[probe-slots]\n");
    ProbeFake object;
    void** original = *reinterpret_cast<void***>(&object);

    g_probeStop.store(false, std::memory_order_relaxed);
    std::thread worker(ProbeWorker, &object);
    Sleep(30);

    std::vector<bone::SlotProbe> probes;
    const bool ok = bone::ProbeSlots(reinterpret_cast<void**>(&object), 0, 3, 20, probes);

    g_probeStop.store(true, std::memory_order_relaxed);
    worker.join();

    Check(ok, "probe installed at least one stub");
    Check(*reinterpret_cast<void***>(&object) == original,
          "probe restores the exact original vptr");
    Check(object.A() == 11 && object.B() == 22 && object.C() == 33 && object.D() == 44,
          "virtual calls still work after the probe");

    int perFrame = 0;
    for (const auto& probe : probes)
    {
        if (probe.perFrame && probe.calls >= 16 && probe.calls <= 24)
        {
            ++perFrame;
        }
    }
    Check(perFrame >= 3, "at least 3 slots measured as per-frame");
}

static void TestCallHook()
{
    std::printf("[call-site]\n");
    const uintptr_t target = reinterpret_cast<uintptr_t>(&TargetAdd);
    Check(CallerOne(3) == 10, "baseline caller");

    const uintptr_t site = FindCallSiteTo(reinterpret_cast<uintptr_t>(&CallerOne), target, 64);
    Check(site != 0, "found E8 call site to TargetAdd");

    CallHook hook;
    Status status = hook.Attach(site, reinterpret_cast<void*>(&DetourAdd));
    Check(status == Status::Ok, "attach", StatusText(status));
    Check(CallerOne(3) == 100, "detour rewrote result (10 * 10)");

    auto original = hook.CallOriginal<int (*)(int, int)>(3, 7);
    Check(original == 10, "original target still callable through trampoline-free path");

    hook.Restore();
    Check(CallerOne(3) == 10, "restore");
}

static void TestMovement()
{
    std::printf("[movement]\n");
    const move::Params params = move::Params::Csgo();
    const float dt = 1.0f / 64.0f;

    // 1) 地面上 0 -> 250
    {
        move::State state;
        state.onGround = true;
        move::Command command;
        command.yawDeg = 0;
        command.forward = 450.0f;
        float elapsed = 0.0f;
        while (move::Length(move::Horizontal(state.velocity)) < 249.9f && elapsed < 3.0f)
        {
            move::StepTick(state, command, params, dt);
            elapsed += dt;
        }
        CheckNear(elapsed, 0.55f, 0.05f, "accel 0->250 (s)");
    }

    // 2) 急停
    {
        move::State state;
        state.onGround = true;
        state.velocity = move::Vec3{250.0f, 0.0f, 0.0f};
        move::Command command;
        command.yawDeg = 0;
        float elapsed = 0.0f;
        const float startX = state.position.x;
        while (move::Length(move::Horizontal(state.velocity)) > 1.0f && elapsed < 3.0f)
        {
            move::StepTick(state, command, params, dt);
            elapsed += dt;
        }
        // 距离 = 位移（position 已按 dt 积分）
        CheckNear(elapsed, 0.41f, 0.05f, "stop time (s)");
        CheckNear(state.position.x - startX, 37.1f, 4.0f, "stop distance (u)");
    }

    // 3) 跳跃
    {
        move::State state;
        state.onGround = true;
        move::Command command;
        command.yawDeg = 0;
        command.jump = true;
        float elapsed = 0.0f;
        float apex = 0.0f;
        bool leftGround = false;
        for (int i = 0; i < 400; ++i)
        {
            move::StepTick(state, command, params, dt);
            command.jump = false;
            elapsed += dt;
            if (state.position.z > apex)
            {
                apex = state.position.z;
            }
            if (!state.onGround)
            {
                leftGround = true;
            }
            if (leftGround && state.landed)
            {
                break;
            }
        }
        // 解析解 57.0u；Source 的「半重力前后各半」积分在 64 tick 的离散采样上是
        // 57.0 + v0*dt/2 = 59.4，这是引擎行为的一部分，不是误差。
        const float analytic = params.jumpImpulse * params.jumpImpulse / (2.0f * params.gravity);
        CheckNear(apex, analytic + params.jumpImpulse * dt * 0.5f, 1.0f, "jump apex (u, discrete)");
        CheckNear(elapsed, 0.755f, 0.06f, "airtime (s)");
    }

    // 4) 空中拉速：wishdir 垂直速度 -> 每 tick 拿满 30
    {
        move::State state;
        state.onGround = false;
        state.position.z = 200.0f;
        state.velocity = move::Vec3{250.0f, 0.0f, 0.0f};
        float gain = 0.0f;
        move::AirStrafeInput(state, 0.0f, +1, params, dt, &gain);
        CheckNear(gain, 30.0f, 0.01f, "air strafe gain per tick (u/s)");

        // 视角每 tick 转 9.6 度（CS:GO 的经典数值），连拉 20 tick
        const float before = move::Length(move::Horizontal(state.velocity));
        for (int i = 0; i < 20; ++i)
        {
            const float yaw = 9.6f * static_cast<float>(i);
            const int side = move::BestAirStrafeSide(state, yaw, params, dt);
            const move::FixInput input = move::AirStrafeInput(state, yaw, side, params, dt, nullptr);
            move::Command command;
            command.yawDeg = yaw;
            command.forward = input.forward;
            command.side = input.side;
            move::StepTick(state, command, params, dt);
        }
        const float after = move::Length(move::Horizontal(state.velocity));
        char buffer[160];
        std::snprintf(buffer, sizeof(buffer), "(%.1f -> %.1f, +%.1f in 0.31s)", before, after,
                      after - before);
        // 关键事实：每 tick 加的是「速度矢量的 30 u/s 垂直分量」，不是「速度大小 +30」。
        // 垂直分量对大小的一阶增量 ~ 900/(2v)≈1.8 u/s，所以 20 tick 只涨 30~45。
        // 这正是 CS:GO 空中拉速「看起来慢、但要转视角持续叠」的数学原因。
        Check(after > before + 30.0f && after < before + 45.0f, "20 ticks air strafe: +30..+45 u/s", buffer);
    }

    // 5) bhop 裁速
    {
        move::State state;
        state.onGround = true;
        state.velocity = move::Vec3{400.0f, 0.0f, 0.0f};
        move::Command command;
        command.yawDeg = 0;
        command.jump = true;
        move::StepTick(state, command, params, dt);
        char buffer[96];
        std::snprintf(buffer, sizeof(buffer), "(speed %.1f)", move::Length(move::Horizontal(state.velocity)));
        Check(std::fabs(move::Length(move::Horizontal(state.velocity)) - 250.0f) < 1.0f,
              "jump clamps 400 -> 250", buffer);

        move::Params bhop = params;
        bhop.bunnyhop = true;
        move::State fast;
        fast.onGround = true;
        fast.velocity = move::Vec3{400.0f, 0.0f, 0.0f};
        move::StepTick(fast, command, bhop, dt);
        Check(move::Length(move::Horizontal(fast.velocity)) > 390.0f, "bunnyhop keeps 400");
    }

    // 6) counter-strafe 输入方向
    {
        move::State state;
        state.onGround = true;
        state.velocity = move::Vec3{250.0f, 0.0f, 0.0f};
        const move::FixInput input = move::CounterStrafeInput(state, 0.0f, params);
        CheckNear(input.forward, -250.0f, 1.0f, "counter-strafe pulls backwards");
        CheckNear(input.side, 0.0f, 1.0f, "counter-strafe has no lateral");
    }

    // 7) subtick 量化
    {
        move::SubTickPolicy policy;
        CheckNear(move::QuantizeSubTickTime(0.007f, policy), 0.0f, 0.0001f, "subtick snaps down");
        CheckNear(move::QuantizeSubTickTime(0.012f, policy), 0.015625f, 0.0001f, "subtick snaps up");
        policy.perTickOnly = false;
        CheckNear(move::QuantizeSubTickTime(0.007f, policy), 0.007f, 0.0001f, "subtick passthrough");
    }

    // 8) 后坐衰减
    {
        move::Punch punch{2.0f, 1.0f};
        punch = move::DecayPunch(punch, 9.0f, 1.0f / 64.0f);
        CheckNear(punch.pitch, 2.0f * std::exp(-9.0f / 64.0f), 0.001f, "punch decay one tick");
    }
}

// ---------------------------------------------------------------- 新模块

static void TestBone()
{
    // Transform32 = pos(12) + pad(4) + quat(16)，CS2 的带 16 字节对齐布局
    const int bones = 8;
    std::vector<float> buffer(static_cast<size_t>(bones) * 8, 0.0f);
    for (int i = 0; i < bones; ++i)
    {
        float* bone = &buffer[static_cast<size_t>(i) * 8];
        bone[0] = static_cast<float>(i);
        bone[7] = 1.0f; // 单位四元数 (0,0,0,1)
    }

    const uintptr_t base = reinterpret_cast<uintptr_t>(buffer.data());
    bone::Skeleton skeleton = bone::Detect(base, bones);
    Check(skeleton.Valid(), "bone detect accepts transform32", skeleton.evidence.c_str());
    Check(skeleton.layout == bone::Layout::Transform32, "bone detect layout");
    Check(skeleton.count == bones, "bone detect count");

    // 全 0 缓冲必须被拒：布局没确认就绝不写内存
    std::vector<float> zeros(static_cast<size_t>(bones) * 8, 0.0f);
    Check(!bone::Detect(reinterpret_cast<uintptr_t>(zeros.data()), bones).Valid(),
          "bone detect rejects zeroed buffer");

    // 先把弯曲关掉：bendStrength=0 时每根骨吃满 delta，验证的是旋转数学本身
    bone::Settings rigid;
    rigid.enabled = true;
    rigid.slot = -1; // 只算不写
    rigid.bendStrength = 0.0f;
    bone::Start(rigid);

    // 绕 Y 轴 90°：(1,0,0) -> (0,0,-1)
    const float pivot[3] = {0.0f, 0.0f, 0.0f};
    bone::Rotation rotation;
    rotation.yawDeg = 90.0f;
    const int written = bone::Rotate(skeleton, rotation, pivot);
    Check(written == bones, "bone rotate writes all bones");

    const float* second = &buffer[8];
    CheckNear(second[0], 0.0f, 0.001f, "bone rotate: x -> 0");
    CheckNear(second[2], -1.0f, 0.001f, "bone rotate: z -> -1");
    const float norm = std::sqrt(second[4] * second[4] + second[5] * second[5] +
                                 second[6] * second[6] + second[7] * second[7]);
    CheckNear(norm, 1.0f, 0.001f, "bone rotate keeps quat unit");

    // 打开弯曲：末端（序号大）跟随多于根端，这才是「甩」而不是「铁板」
    bone::Settings bent;
    bent.enabled = true;
    bent.slot = -1;
    bent.bendStrength = 0.55f;
    bone::Start(bent);

    std::vector<float> bentBuffer(static_cast<size_t>(bones) * 8, 0.0f);
    for (int i = 0; i < bones; ++i)
    {
        bentBuffer[static_cast<size_t>(i) * 8] = static_cast<float>(i);
        bentBuffer[static_cast<size_t>(i) * 8 + 7] = 1.0f;
    }
    bone::Skeleton bentSkeleton = bone::Detect(reinterpret_cast<uintptr_t>(bentBuffer.data()), bones);
    bone::Rotate(bentSkeleton, rotation, pivot);
    const float rootMoved = std::fabs(bentBuffer[static_cast<size_t>(1) * 8 + 2]);
    const float tipMoved = std::fabs(bentBuffer[static_cast<size_t>(bones - 1) * 8 + 2]);
    Check(tipMoved > rootMoved + 0.1f, "bone bend: tip follows more than root");

    // 枢轴在骨上时该骨位置不动
    std::vector<float> pinned(static_cast<size_t>(bones) * 8, 0.0f);
    for (int i = 0; i < bones; ++i)
    {
        pinned[static_cast<size_t>(i) * 8 + 7] = 1.0f;
    }
    bone::Skeleton atOrigin = bone::Detect(reinterpret_cast<uintptr_t>(pinned.data()), bones);
    const float origin[3] = {0.0f, 0.0f, 0.0f};
    bone::Rotate(atOrigin, rotation, origin);
    CheckNear(pinned[0], 0.0f, 0.0001f, "bone rotate: pivot bone untouched");

    bone::Settings settings;
    settings.enabled = false;
    Check(!bone::Start(settings), "bone start stays off when disabled");
    CheckNear(bone::Tick(0.016f), 0.0f, 0.0001f, "bone tick idle returns 0");
}

static void TestCamera()
{
    cam::Settings settings;
    settings.enabled = true;
    Check(cam::Start(settings), "cam start");

    const float dt = 1.0f / 64.0f;
    LocalGameState state;
    state.grounded = true;
    cam::Tick(dt, state); // 播下 grounded 的种子

    state.grounded = false;
    cam::Tick(dt, state);
    Check(cam::Pitch() < -0.005f, "cam jump kick lifts the view");

    state.grounded = true;
    state.vz = -400.0f;
    float peak = 0.0f;
    for (int i = 0; i < 120; ++i)
    {
        cam::Tick(dt, state);
        peak = std::max(peak, cam::Pitch());
    }
    Check(peak > 0.01f, "cam landing peaks downward");
    Check(view::Get(view::Slot::Camera).pitch != 0.0f, "cam publishes to view slot");

    state.vz = 0.0f;
    for (int i = 0; i < 400; ++i)
    {
        cam::Tick(dt, state);
    }
    CheckNear(cam::Pitch(), 0.0f, 0.02f, "cam spring converges");

    state.strafe = 1.0f;
    for (int i = 0; i < 200; ++i)
    {
        cam::Tick(dt, state);
    }
    CheckNear(cam::Roll(), 1.2f, 0.1f, "cam roll follows strafe");

    cam::Stop();
    Check(view::Get(view::Slot::Camera).pitch == 0.0f, "cam stop clears slot");
}

static void TestRecoil()
{
    recoil::Settings settings;
    settings.enabled = true;
    Check(recoil::Start(settings), "recoil start");

    recoil::OnShot(WeaponClass::Rifle);
    CheckNear(recoil::Pitch(), -1.55f, 0.01f, "recoil: rifle punch -1.55 (view up)");
    CheckNear(view::Get(view::Slot::Recoil).pitch, 1.55f, 0.01f, "recoil: compensation pushes down");
    CheckNear(recoil::Yaw(), 0.32f, 0.01f, "recoil: first shot yaws right");

    recoil::OnShot(WeaponClass::Rifle);
    CheckNear(recoil::Yaw(), 0.0f, 0.01f, "recoil: second shot alternates yaw back");
    Check(recoil::Current().shots == 2, "recoil: shot counter");

    // 半自动手枪的竖直量应小于步枪
    const float riflePitch = recoil::Pitch();
    recoil::Start(settings);
    recoil::OnShot(WeaponClass::Pistol);
    Check(std::fabs(recoil::Pitch()) < std::fabs(riflePitch) * 0.7f, "recoil: pistol scales below rifle");

    recoil::Start(settings);
    recoil::OnShot(WeaponClass::Rifle);
    const float before = recoil::Pitch();
    for (int i = 0; i < 64; ++i)
    {
        recoil::Tick(1.0f / 64.0f);
    }
    Check(std::fabs(recoil::Pitch()) < std::fabs(before) * 0.4f, "recoil decays back to zero");

    // 未知类别不产生 punch
    recoil::Start(settings);
    recoil::OnShot(WeaponClass::Unknown);
    CheckNear(recoil::Pitch(), 0.0f, 0.0001f, "recoil ignores unknown weapon");

    recoil::Stop();
}

static void TestPrediction()
{
    pred::Settings settings;
    settings.enabled = true;
    settings.airAssist = true;
    settings.counterAssist = true;
    Check(pred::Start(settings), "pred start");

    view::Clear();
    view::Set(view::Slot::Camera, 3.0f, 0.0f, 1.0f);
    view::Set(view::Slot::Recoil, 1.5f, -0.5f, 0.0f);
    float angles[3] = {10.0f, 20.0f, 0.0f};
    Check(pred::ApplyViewAdditive(angles), "pred applies additive");
    CheckNear(angles[0], 14.5f, 0.001f, "pred: pitch sums both slots");
    CheckNear(angles[1], 19.5f, 0.001f, "pred: yaw sums both slots");
    CheckNear(angles[2], 1.0f, 0.001f, "pred: roll from camera slot");

    view::Clear();
    Check(!pred::ApplyViewAdditive(angles), "pred no-op when additive empty");

    LocalGameState air;
    air.grounded = false;
    air.vx = 250.0f;
    air.yaw = 0.0f;
    const pred::Assist assist = pred::Solve(air, true, false, 1.0f / 64.0f);
    Check(assist.active, "pred: air assist active while airborne");
    Check(std::fabs(assist.side) > 1.0f, "pred: air assist emits lateral input");

    LocalGameState ground;
    ground.grounded = true;
    ground.vx = 250.0f;
    const pred::Assist stop = pred::Solve(ground, true, true, 1.0f / 64.0f);
    Check(stop.active && stop.forward < -10.0f, "pred: counter-strafe assist pushes backwards");

    // 量化是「就近吸附到 tick 边界，并夹在 [0, tick]」：
    // 0.020 落在 1.28 个 tick -> 吸到 1 个 tick；0.007 -> 0；0.012 -> 1
    CheckNear(pred::QuantizeTickTime(0.02f), 0.015625f, 0.0001f, "pred: quantize 0.020 -> 0.015625");
    CheckNear(pred::QuantizeTickTime(0.007f), 0.0f, 0.0001f, "pred: quantize 0.007 -> 0");
    CheckNear(pred::QuantizeTickTime(0.012f), 0.015625f, 0.0001f, "pred: quantize 0.012 -> 0.015625");

    pred::Stop();
    Check(!pred::Active(), "pred stop");
}

// ---------------------------------------------------------------- 数学层

static void TestMath()
{
    using namespace feel::math;

    // 右手系 + Z 向上：X × Y = Z
    const Vec3 up = Cross(Vec3{1, 0, 0}, Vec3{0, 1, 0});
    CheckNear(up.z, 1.0f, 1e-4f, "math: X cross Y = Z (right-handed)");

    // 绕 +Z 转 +90°：X 轴 -> Y 轴
    const Quat qz = FromAxisAngle(Vec3{0, 0, 1}, 90.0f);
    const Vec3 turned = Rotate(qz, Vec3{1, 0, 0});
    CheckNear(turned.x, 0.0f, 1e-4f, "math: Z90 x-component");
    CheckNear(turned.y, 1.0f, 1e-4f, "math: Z90 y-component");

    // FromEuler 的 yaw 与绕 Z 轴一致
    const Vec3 yawed = Rotate(FromEuler(0.0f, 90.0f, 0.0f), Vec3{1, 0, 0});
    CheckNear(yawed.y, 1.0f, 1e-4f, "math: FromEuler yaw 90 -> Y");

    // 四元数始终单位化
    const Quat messy = Normalized(Quat{1.0f, 2.0f, 3.0f, 4.0f});
    CheckNear(Length(Vec3{messy.x, messy.y, messy.z}), std::sqrt(1.0f - messy.w * messy.w), 1e-3f,
              "math: normalized quaternion unit length");

    // Slerp 端点精确
    const Quat target = FromAxisAngle(Vec3{0, 0, 1}, 90.0f);
    const Quat atZero = Slerp(Identity(), target, 0.0f);
    const Quat atOne = Slerp(Identity(), target, 1.0f);
    CheckNear(atZero.w, 1.0f, 1e-5f, "math: slerp t=0 identity");
    CheckNear(atOne.w, target.w, 1e-4f, "math: slerp t=1 target");

    // 绕枢轴 180°：(2,0,0) 绕 (1,0,0) -> (0,0,0)
    const Mat4 about = RotationAboutPivot(FromAxisAngle(Vec3{0, 0, 1}, 180.0f), Vec3{1, 0, 0});
    const Vec3 spun = TransformPoint(about, Vec3{2, 0, 0});
    CheckNear(spun.x, 0.0f, 1e-3f, "math: pivot 180 x");
    CheckNear(spun.y, 0.0f, 1e-3f, "math: pivot 180 y");

    // TRS：先缩放、再旋转、再平移
    const Mat4 trs = FromTRS(Vec3{5, 0, 0}, FromAxisAngle(Vec3{0, 0, 1}, 90.0f), Vec3{2, 2, 2});
    const Vec3 trsPoint = TransformPoint(trs, Vec3{1, 0, 0});
    CheckNear(trsPoint.x, 5.0f, 1e-3f, "math: trs translate");
    CheckNear(trsPoint.y, 2.0f, 1e-3f, "math: trs scale then rotate");

    // 刚体逆变换能还原（InverseRigid 只处理 R/t，不含缩放，所以缩放必须为 1）
    const Mat4 rigidOnly = FromTRS(Vec3{5, 0, 0}, FromAxisAngle(Vec3{0, 0, 1}, 90.0f), Vec3{1, 1, 1});
    const Vec3 rigidPoint = TransformPoint(rigidOnly, Vec3{1, 0, 0});
    const Vec3 restored = TransformPoint(InverseRigid(rigidOnly), rigidPoint);
    CheckNear(restored.x, 1.0f, 1e-3f, "math: inverse rigid roundtrip");
}

// ---------------------------------------------------------------- 骨骼层级

static void TestBonePose()
{
    using namespace feel::math;

    bone::Pose pose;
    pose.Resize(3);
    pose.parent = {-1, 0, 1};
    pose.local[0].position = Vec3{0, 0, 0};
    pose.local[1].position = Vec3{10, 0, 0};
    pose.local[2].position = Vec3{0, 0, 5};
    pose.ComputeWorld();

    CheckNear(pose.WorldPosition(2).x, 10.0f, 1e-4f, "bone: chain world x");
    CheckNear(pose.WorldPosition(2).z, 5.0f, 1e-4f, "bone: chain world z");

    // 旋转根骨 90°，子骨必须跟着走（层级生效）
    pose.local[0].rotation = FromAxisAngle(Vec3{0, 0, 1}, 90.0f);
    pose.ComputeWorld();
    CheckNear(pose.WorldPosition(1).x, 0.0f, 1e-3f, "bone: child follows root (x)");
    CheckNear(pose.WorldPosition(1).y, 10.0f, 1e-3f, "bone: child follows root (y)");

    // 权重衰减：根端 0 附近小、末端大；bendStrength=0 时整块刚性（全 1）
    // 注意：near / far 是 windows.h 的宏，不能拿来当变量名
    const float rootWeight = bone::Falloff(0, 8, 0.55f);
    const float tipWeight = bone::Falloff(7, 8, 0.55f);
    Check(tipWeight > rootWeight, "bone: falloff increases toward tip");
    CheckNear(bone::Falloff(0, 8, 0.0f), 1.0f, 1e-5f, "bone: bend=0 is rigid");

    // 曲线端点严格 0、谷底约 -1
    CheckNear(bone::DrawShape(0.0f), 0.0f, 1e-6f, "bone: draw curve t=0");
    CheckNear(bone::DrawShape(1.0f), 0.0f, 1e-4f, "bone: draw curve t=1");
    CheckNear(bone::DrawShape(0.25f), -1.0f, 0.05f, "bone: draw curve trough");

    // weight=0 的 delta 必须是单位四元数（不旋转）
    bone::DrawCurve curve;
    const Quat none = bone::DrawDelta(0.0f, curve, 3, 8);
    CheckNear(none.w, 1.0f, 1e-5f, "bone: zero weight is identity");

    // 刚体旋转不改变骨间距
    bone::Pose rigid;
    rigid.Resize(2);
    rigid.parent = {-1, 0};
    rigid.local[0].position = Vec3{0, 0, 0};
    rigid.local[1].position = Vec3{1, 0, 0};
    rigid.ComputeWorld();
    const float before = Length(rigid.WorldPosition(0) - rigid.WorldPosition(1));
    bone::RotateAboutPivot(rigid, FromAxisAngle(Vec3{0, 0, 1}, 37.0f), Vec3{0, 0, 0}, 1.0f);
    rigid.ComputeWorld();
    const float after = Length(rigid.WorldPosition(0) - rigid.WorldPosition(1));
    CheckNear(after, before, 1e-3f, "bone: pivot rotation is rigid");
}

// ---------------------------------------------------------------- 相机 bob 采样

static float MaxAbsUp(vbob::Settings settings, float speed, int steps, float* minOut = nullptr)
{
    vbob::Start(settings);
    float peak = 0.0f, low = 0.0f;
    for (int i = 0; i < steps; ++i)
    {
        const vbob::Sample s = vbob::Tick(1.0f / 64.0f, speed, 0.0f);
        peak = std::max(peak, s.cameraUp);
        low = std::min(low, s.cameraUp);
    }
    vbob::Stop();
    if (minOut) *minOut = low;
    return peak;
}

static void TestViewBob()
{
    vbob::Settings settings;
    settings.enabled = true;
    settings.camera = true;
    settings.viewmodel = true;
    settings.params.cl_bobcycle = 1.0f;
    settings.params.cl_bobup = 0.5f;
    settings.params.cl_bob = 0.002f;

    Check(vbob::Start(settings), "vbob start");
    // 满速 cl_bobcycle=1s：64 个 1/64 秒之后应当正好走完一个周期
    vbob::Sample sample{};
    for (int i = 0; i < 64; ++i)
    {
        sample = vbob::Tick(1.0f / 64.0f, settings.params.speedCap, 0.0f);
    }
    CheckNear(sample.rate, 1.0f, 0.02f, "vbob: full speed rate = 1/cycle");
    CheckNear(sample.phase, 0.0f, 0.02f, "vbob: one cycle returns to phase 0");

    // 速度减半 -> 周期翻倍（相位只走半圈）
    vbob::Stop();
    vbob::Start(settings);
    for (int i = 0; i < 64; ++i)
    {
        sample = vbob::Tick(1.0f / 64.0f, settings.params.speedCap * 0.5f, 0.0f);
    }
    CheckNear(sample.phase, 0.5f, 0.03f, "vbob: half speed -> half cycle");

    // 幅度线性于速度
    float lowFull = 0.0f, lowHalf = 0.0f;
    const float peakFull = MaxAbsUp(settings, 250.0f, 128, &lowFull);
    const float peakHalf = MaxAbsUp(settings, 125.0f, 128, &lowHalf);
    CheckNear(peakFull / peakHalf, 2.0f, 0.05f, "vbob: amplitude linear in speed");

    // 静止时严格为 0
    vbob::Start(settings);
    float stillMax = 0.0f;
    for (int i = 0; i < 64; ++i)
    {
        const vbob::Sample s = vbob::Tick(1.0f / 64.0f, 0.0f, 0.0f);
        stillMax = std::max(stillMax, std::fabs(s.cameraUp));
    }
    vbob::Stop();
    CheckNear(stillMax, 0.0f, 1e-6f, "vbob: no bob while standing still");

    // cl_bobup 偏置：0.3 时向上幅度大于向下幅度
    vbob::Settings biased = settings;
    biased.params.cl_bobup = 0.3f;
    float biasedLow = 0.0f;
    const float biasedHigh = MaxAbsUp(biased, 250.0f, 128, &biasedLow);
    Check(biasedHigh > std::fabs(biasedLow) * 1.1f, "vbob: cl_bobup biases the waveform upward");

    // 视模型采样量级与 bob.cpp 常数一致（0.14*30*ratio≈4.2 封顶）
    vbob::Start(settings);
    float vmMax = 0.0f;
    for (int i = 0; i < 128; ++i)
    {
        const vbob::Sample s = vbob::Tick(1.0f / 64.0f, 250.0f, 0.5f);
        vmMax = std::max(vmMax, std::fabs(s.viewmodelUp));
    }
    vbob::Stop();
    Check(vmMax > 3.0f && vmMax < 5.0f, "vbob: viewmodel up amplitude in bob.cpp range");
}

// ---------------------------------------------------------------- aimpunch 来源

static void TestAimPunch()
{
    punch::Settings settings;
    settings.enabled = true;
    settings.useTelemetry = false;
    settings.pawnPunchOffset = 0;

    Check(punch::Start(settings), "punch start");
    punch::Tick(1.0f / 64.0f, 0);
    Check(punch::CurrentSource() == punch::Source::Model, "punch: no source -> model");
    Check(!punch::Live(), "punch: model fallback is not live");
    punch::Stop();

    // 伪造一个 pawn：偏移 0x40 处放引擎后坐角
    alignas(16) unsigned char pawn[128]{};
    float* angles = reinterpret_cast<float*>(pawn + 0x40);
    angles[0] = -3.0f;
    angles[1] = 1.5f;

    recoil::Settings rs;
    rs.enabled = true;
    rs.compensation = 1.0f;
    recoil::Start(rs);
    view::Clear();

    settings.pawnPunchOffset = 0x40;
    punch::Start(settings);
    punch::Tick(1.0f / 64.0f, reinterpret_cast<uintptr_t>(pawn));
    Check(punch::CurrentSource() == punch::Source::Engine, "punch: engine read from pawn");
    Check(punch::Live(), "punch: engine source is live");
    Check(recoil::EngineLive(), "punch: recoil switched to engine values");
    CheckNear(view::Get(view::Slot::Recoil).pitch, 3.0f, 1e-3f, "punch: pitch negated for compensation");
    CheckNear(view::Get(view::Slot::Recoil).yaw, -1.5f, 1e-3f, "punch: yaw negated for compensation");

    // view_recoil_tracking 缩放补偿量
    punch::Settings tracked = settings;
    tracked.tracking = 0.5f;
    punch::Start(tracked);
    punch::Tick(1.0f / 64.0f, reinterpret_cast<uintptr_t>(pawn));
    CheckNear(view::Get(view::Slot::Recoil).pitch, 1.5f, 1e-3f, "punch: tracking scales compensation");

    // 非法读数（NaN）必须退回模型，绝不写视角
    angles[0] = std::nanf("");
    punch::Tick(1.0f / 64.0f, reinterpret_cast<uintptr_t>(pawn));
    Check(punch::CurrentSource() == punch::Source::Model, "punch: invalid angle rejected");
    Check(!recoil::EngineLive(), "punch: invalid angle does not stay live");

    punch::Stop();
    recoil::Stop();
    view::Clear();
}

static std::wstring TempDir()
{
    // 用当前工作目录而不是 %TEMP%：本机 %TEMP% 是 8.3 短路径，CreateDirectoryW 会失败。
    wchar_t path[MAX_PATH]{};
    GetCurrentDirectoryW(MAX_PATH, path);
    std::wstring dir = std::wstring(path) + L"\\hooktest-tmp\\";
    CreateDirectoryW(dir.c_str(), nullptr);
    return dir;
}

static void TestEyeOffset()
{
    std::printf("\n[eye] 视线偏移标定与写入\n");

    // 造一块假 pawn：0x100 处 (0,0,64)，0x200 处 (3,3,64)，0x300 处 (0,0,200)。
    // 只有第一个能通过 ScanTriples 的判据（x/y 接近 0 且 z 合理）。
    std::vector<uint8_t> pawn(0x400, 0);
    auto put = [&](size_t off, float x, float y, float z) {
        std::memcpy(pawn.data() + off, &x, 4);
        std::memcpy(pawn.data() + off + 4, &y, 4);
        std::memcpy(pawn.data() + off + 8, &z, 4);
    };
    put(0x100, 0, 0, 64);
    put(0x200, 3, 3, 64);
    put(0x300, 0, 0, 200);
    const uintptr_t base = reinterpret_cast<uintptr_t>(pawn.data());

    std::vector<eye::Triple> stand;
    Check(eye::ScanTriples(base, 0x400, stand), "eye: scan reads a fake pawn");
    Check(stand.size() == 1 && stand[0].offset == 0x100, "eye: only (0,0,64) qualifies",
          stand.size() == 1 ? "" : "candidate count mismatch");

    // 蹲下：只有 0x100 掉到 46 —— 这就是 m_vecViewOffset 的指纹。
    put(0x100, 0, 0, 46);
    std::vector<eye::Triple> crouch;
    eye::ScanTriples(base, 0x400, crouch);
    float drop = 0.0f;
    Check(eye::DiffStandCrouch(stand, crouch, 6.0f, 30.0f, &drop) == 0x100,
          "eye: stand/crouch diff locks the offset");
    CheckNear(drop, 18.0f, 1e-3f, "eye: crouch drop is 18u");

    // 两个候选同时变化 = 歧义，宁可不写。
    put(0x100, 0, 0, 64);
    put(0x200, 3, 3, 46);
    std::vector<eye::Triple> ambiguous;
    eye::ScanTriples(base, 0x400, ambiguous);
    Check(eye::DiffStandCrouch(stand, ambiguous) == -1, "eye: ambiguous diff returns -1");

    CheckNear(eye::UpdateBase(67.0f, 3.0f), 64.0f, 1e-4f, "eye: base removes our own delta");

    // 未标定时一个字节都不许写。
    eye::Settings off{};
    off.enabled = true;
    off.offset = -1;
    eye::Start(off);
    put(0x100, 0, 0, 64);
    CheckNear(eye::Tick(base, 5.0f), 0.0f, 1e-6f, "eye: uncalibrated writes nothing");
    float z = 0.0f;
    eye::ReadZ(base, 0x100, z);
    CheckNear(z, 64.0f, 1e-6f, "eye: value untouched when uncalibrated");

    // 标定后：写 base+delta，且下一帧不会自激累积。
    eye::Settings on{};
    on.enabled = true;
    on.offset = 0x100;
    on.gain = 1.0f;
    on.maxDelta = 6.0f;
    eye::Start(on);
    CheckNear(eye::Tick(base, 3.0f), 67.0f, 1e-4f, "eye: writes base+delta");
    CheckNear(eye::LastApplied(), 3.0f, 1e-5f, "eye: remembers applied delta");
    CheckNear(eye::Tick(base, 0.0f), 64.0f, 1e-4f, "eye: no accumulation across frames");
    CheckNear(eye::Tick(base, 100.0f), 70.0f, 1e-4f, "eye: maxDelta clamps the write");

    eye::Tick(base, 2.0f);
    eye::Stop();
    eye::ReadZ(base, 0x100, z);
    CheckNear(z, 64.0f, 1e-4f, "eye: Stop withdraws its own delta");
}

static void TestProbeScan()
{
    std::printf("\n[probe] 对象发现 / 骨骼搜索 / 槽标定\n");

    Check(!probe::LooksLikePointer(0x1000), "probe: low address rejected");
    Check(!probe::LooksLikePointer(0x10000003), "probe: misaligned rejected");
    Check(probe::LooksLikePointer(0x10000000), "probe: heap address accepted");

    struct Fake
    {
        void* vtable;
        uint64_t field;
    };
    Fake fake{};
    fake.vtable = &fake.field;
    const uintptr_t fakeAddr = reinterpret_cast<uintptr_t>(&fake);
    ModuleInfo module{};
    module.base = fakeAddr - 0x100000; // 让 fake 与 buffer 都落在「模块」里
    module.size = 0x200000;
    Check(probe::VtableInModule(reinterpret_cast<uintptr_t>(&fake.vtable), module),
          "probe: vtable inside module accepted");
    Check(!probe::VtableInModule(0x7FF000000000ULL, module), "probe: vtable outside module rejected");

    // 一块内存里有两个 8 字节值：一个指向 fake，另一个是垃圾。
    std::vector<uint8_t> buffer(0x80, 0);
    std::memcpy(buffer.data() + 0x18, &fakeAddr, 8);
    std::memcpy(buffer.data() + 0x30, &module.base, 8);
    std::vector<probe::Object> objects;
    probe::FindObjects(reinterpret_cast<uintptr_t>(buffer.data()), buffer.size(), module, objects);
    Check(objects.size() == 1 && objects[0].address == fakeAddr, "probe: field pointer -> object");

    // 骨骼搜索：holder 的 +0x20 放一个合成骨架。
    const int bones = 8;
    std::vector<uint8_t> skeleton(static_cast<size_t>(bones) * 32, 0);
    const float identity[4] = {0.0f, 0.0f, 0.0f, 1.0f};
    for (int i = 0; i < bones; ++i)
    {
        float pos[3] = {static_cast<float>(i), 0.0f, 64.0f};
        std::memcpy(skeleton.data() + static_cast<size_t>(i) * 32, pos, sizeof(pos));
        std::memcpy(skeleton.data() + static_cast<size_t>(i) * 32 + 16, identity, sizeof(identity));
    }
    std::vector<uint8_t> holder(0x200, 0);
    const uintptr_t skeletonAddr = reinterpret_cast<uintptr_t>(skeleton.data());
    std::memcpy(holder.data() + 0x20, &skeletonAddr, 8);
    const uintptr_t holderAddr = reinterpret_cast<uintptr_t>(holder.data());

    std::vector<probe::SkeletonHit> hits;
    probe::SearchSkeleton({holderAddr}, module, hits);
    // 扫描范围是 0x800、候选上限 8；毗邻内存里也可能有指针，所以只要求
    // 「至少有一个命中是 holder + 0x20 的合成骨架」，不要求唯一。
    bool foundSkeleton = false;
    for (const auto& hit : hits)
    {
        if (hit.fieldOffset == 0x20 && hit.depth == 2 && hit.skeleton.count == bones)
        {
            foundSkeleton = true;
            break;
        }
    }
    char hitDetail[96];
    std::snprintf(hitDetail, sizeof(hitDetail), "(hits=%zu)", hits.size());
    Check(foundSkeleton, "probe: skeleton found through a field pointer", hitDetail);

    // 槽标定：每帧一次的槽优先，偏离太多的丢弃。
    std::vector<bone::SlotProbe> probes{{4, 3, false}, {5, 30, true}, {6, 61, false}, {7, 29, true}};
    Check(probe::PickPerFrameSlot(probes, 30) == 5, "probe: picks the per-frame slot");
    std::vector<bone::SlotProbe> wild{{3, 900, false}, {4, 1, false}};
    Check(probe::PickPerFrameSlot(wild, 30) == -1, "probe: rejects wild call counts");

    // 槽号持久化往返。
    const std::wstring dir = TempDir();
    Check(probe::SaveSlot(dir, 17), "probe: slot persisted");
    Check(probe::LoadSlot(dir) == 17, "probe: slot reloaded");
    const std::wstring empty = dir + L"none\\";
    Check(probe::LoadSlot(empty) == -1, "probe: missing file -> -1");

    // 骨骼自证必须拒绝垃圾内存。
    std::vector<uint8_t> garbage(0x400, 0xCD);
    Check(!bone::Detect(reinterpret_cast<uintptr_t>(garbage.data())).Valid(),
          "probe: garbage rejected as skeleton");
}

static void TestUsercmd()
{
    std::printf("\n[ucmd] CUserCmd 字段自证\n");

    std::vector<uint8_t> cmd(0x200, 0);
    auto putf = [&](size_t off, float v) { std::memcpy(cmd.data() + off, &v, 4); };
    putf(0x40, 12.5f);
    putf(0x44, -37.25f);
    putf(0x48, 0.0f);
    putf(0x4C, 450.0f);
    putf(0x50, -450.0f);
    putf(0x54, 0.0f);

    ucmd::Layout layout{};
    Check(ucmd::Detect(cmd.data(), cmd.size(), 12.5f, -37.25f, layout),
          "ucmd: detected from eye angles");
    Check(layout.viewAngles == 0x40, "ucmd: viewAngles offset");
    Check(layout.forwardMove == 0x4C && layout.sideMove == 0x50 && layout.upMove == 0x54,
          "ucmd: move offsets follow viewAngles");
    Check(layout.score >= 3, "ucmd: plausible move floats raise the score");
    Check(!layout.evidence.empty(), "ucmd: evidence string filled");

    // 角度对不上 = 这块缓冲不是本 tick 的 cmd，必须拒绝。
    ucmd::Layout wrong{};
    Check(!ucmd::Detect(cmd.data(), cmd.size(), 40.0f, -37.25f, wrong), "ucmd: wrong pitch rejected");
    Check(!ucmd::Detect(cmd.data(), cmd.size(), 12.5f, 100.0f, wrong), "ucmd: wrong yaw rejected");

    // ±180 环绕：refYaw 179 与 cmd 里的 -179 只差 2°。
    std::vector<uint8_t> wrapped(0x100, 0);
    auto putw = [&](size_t off, float v) { std::memcpy(wrapped.data() + off, &v, 4); };
    putw(0x20, 5.0f);
    putw(0x24, -179.0f);
    putw(0x28, 0.0f);
    ucmd::Layout wrappedLayout{};
    Check(ucmd::Detect(wrapped.data(), wrapped.size(), 5.0f, 179.0f, wrappedLayout),
          "ucmd: yaw wrap-around accepted");
    CheckNear(ucmd::AngleDelta(179.0f, -179.0f), -2.0f, 1e-4f, "ucmd: AngleDelta wraps");

    // 偏移持久化往返。
    const std::wstring dir = TempDir();
    Check(ucmd::SaveLayout(dir, layout), "ucmd: layout persisted");
    ucmd::Layout loaded{};
    Check(ucmd::LoadLayout(dir, loaded), "ucmd: layout reloaded");
    Check(loaded.viewAngles == layout.viewAngles && loaded.forwardMove == layout.forwardMove,
          "ucmd: reloaded values match");
    const std::wstring empty = dir + L"none\\";
    ucmd::Layout missing{};
    Check(!ucmd::LoadLayout(empty, missing), "ucmd: missing file rejected");
}



static void TestSigBuild()
{
    // 真实序言：client.dll 0xD04140（CreateMove）
    const uint8_t prologue[] = {0x48, 0x8B, 0xC4, 0x4C, 0x89, 0x40, 0x18, 0x48, 0x89, 0x48,
                                0x08, 0x55, 0x53, 0x57, 0x41, 0x55, 0x48, 0x8D, 0xA8, 0x08,
                                0xFF, 0xFF, 0xFF, 0x48, 0x81, 0xEC, 0xD8, 0x01, 0x00, 0x00};
    feel::sig::Signature signature;
    Check(feel::sig::Build(prologue, sizeof(prologue), 24, signature), "sig: build from real prologue");
    Check(signature.Length() == 24, "sig: length honoured");
    bool headFixed = true;
    for (int i = 0; i < 4; ++i) headFixed = headFixed && signature.mask[static_cast<size_t>(i)] != 0;
    Check(headFixed, "sig: prologue head stays fixed (no bogus wildcard)");

    // 48 8D A8 disp32：disp32 落在第 19..22 字节，必须打野
    int wild = 0;
    for (int i = 19; i <= 22; ++i) wild += signature.mask[static_cast<size_t>(i)] == 0 ? 1 : 0;
    Check(wild == 4, "sig: rip-relative disp32 wildcarded");
    Check(signature.mask[23] != 0, "sig: next instruction byte stays fixed");

    // 格式往返
    feel::sig::Signature parsed;
    Check(feel::sig::Signature::Parse(signature.Format(), parsed), "sig: parse own text");
    Check(parsed.Format() == signature.Format(), "sig: format is stable");
    Check(parsed.Wildcards() == signature.Wildcards(), "sig: wildcard count round-trips");

    // 唯一性扫描 + 打野证明
    std::vector<uint8_t> haystack(4096, 0xCC);
    std::memcpy(haystack.data() + 512, prologue, sizeof(prologue));
    std::vector<size_t> hits;
    Check(feel::sig::FindAll(haystack.data(), haystack.size(), signature, hits, 8) == 1,
          "sig: single hit in synthetic body");
    haystack[512 + 20] ^= 0x7F; // 改打野字节
    Check(feel::sig::FindAll(haystack.data(), haystack.size(), signature, hits, 8) == 1,
          "sig: wildcarded byte does not break the match");
    haystack[512 + 0] ^= 0xFF; // 改固定字节
    Check(feel::sig::FindAll(haystack.data(), haystack.size(), signature, hits, 8) == 0,
          "sig: fixed byte breaks the match");
}

static void TestCalibrator()
{
    // 假 pawn：候选三元组落在 offset 0x10，x/y 恒 0，z 会从 64 掉到 46。
    std::vector<float> memory(64, 0.0f);
    const uintptr_t pawn = reinterpret_cast<uintptr_t>(memory.data());
    const int zIndex = 0x10 / 4 + 2;
    memory[zIndex] = 64.0f;
    std::vector<feel::eye::Triple> candidates;
    candidates.push_back(feel::eye::Triple{0x10, 0.0f, 0.0f, 64.0f});

    feel::eye::CalibSettings settings;
    settings.plateauTicks = 8;
    feel::eye::Calibrator calibrator;
    calibrator.Begin(settings);
    Check(calibrator.Phase() == feel::eye::CalibPhase::WaitStand, "calib: begins in WaitStand");

    for (int i = 0; i < 8; ++i) calibrator.Feed(pawn, candidates, true, 0.0f, false);
    Check(calibrator.Phase() == feel::eye::CalibPhase::WaitCrouch, "calib: stand plateau then WaitCrouch");

    // 斜坡帧：抖动超过 tolerance 时必须把窗口清空，不能当成平台
    for (int i = 0; i < 6; ++i)
    {
        memory[zIndex] = (i % 2) ? 60.0f : 46.0f;
        calibrator.Feed(pawn, candidates, true, 0.0f, true);
    }
    Check(!calibrator.Locked(), "calib: jittering frames never lock");

    memory[zIndex] = 46.0f;
    for (int i = 0; i < 12 && !calibrator.Locked(); ++i) calibrator.Feed(pawn, candidates, true, 0.0f, true);
    Check(calibrator.Locked(), "calib: stable crouch plateau locks");
    Check(calibrator.Offset() == 0x10, "calib: locked offset == 0x10");
    CheckNear(calibrator.Status().drop, 18.0f, 0.5f, "calib: measured stand->crouch drop");

    // 空中必须打断窗口
    memory[zIndex] = 64.0f;
    calibrator.Invalidate("test");
    for (int i = 0; i < 4; ++i) calibrator.Feed(pawn, candidates, true, 0.0f, false);
    calibrator.Feed(pawn, candidates, false, -200.0f, false);
    Check(calibrator.Status().stableTicks == 0, "calib: airborne resets the window");
}

static void TestApplyCommand()
{
    std::vector<uint8_t> buffer(0x100, 0);
    feel::ucmd::Layout layout;
    layout.viewAngles = 0x20;
    layout.forwardMove = 0x2C;
    layout.sideMove = 0x30;
    layout.upMove = 0x34;
    layout.valid = true;
    float angles[3] = {0.0f, 179.0f, 0.0f};
    std::memcpy(buffer.data() + 0x20, angles, sizeof(angles));

    Check(feel::ucmd::ApplyAngles(buffer.data(), buffer.size(), layout, 2.0f, 5.0f, 1.0f),
          "ucmd: applies angle delta");
    float out[3] = {};
    std::memcpy(out, buffer.data() + 0x20, sizeof(out));
    CheckNear(out[0], 2.0f, 1e-4f, "ucmd: pitch added");
    CheckNear(out[1], -176.0f, 1e-3f, "ucmd: yaw wraps past 180");
    CheckNear(out[2], 1.0f, 1e-4f, "ucmd: roll added");
    Check(!feel::ucmd::ApplyAngles(buffer.data(), buffer.size(), layout, 0.0f, 0.0f, 0.0f),
          "ucmd: zero delta writes nothing");

    Check(feel::ucmd::ApplyMove(buffer.data(), buffer.size(), layout, -250.0f, 500.0f),
          "ucmd: applies move input");
    float forward = 0.0f;
    float side = 0.0f;
    std::memcpy(&forward, buffer.data() + 0x2C, 4);
    std::memcpy(&side, buffer.data() + 0x30, 4);
    CheckNear(forward, -250.0f, 1e-4f, "ucmd: forward written");
    CheckNear(side, 450.0f, 1e-4f, "ucmd: side clamped to 450");

    feel::ucmd::Layout invalid;
    Check(!feel::ucmd::ApplyAngles(buffer.data(), buffer.size(), invalid, 1.0f, 1.0f, 0.0f),
          "ucmd: invalid layout rejected");
}

static void TestCmdSource()
{
    // CollectSources：去掉 0、自身模块内、代码段内，并按值去重
    const uintptr_t selfBegin = 0x10000000, selfEnd = 0x20000000;
    const uintptr_t codeBegin = 0x30000000, codeEnd = 0x30100000;
    const uintptr_t good1 = 0x50000000, good2 = 0x60000000;
    const uintptr_t values[6] = {0, selfBegin + 0x40, codeBegin + 0x10, good1, good1, good2};
    feel::cm::Source sources[8] = {};
    const int n = feel::cm::CollectSources(values, 6, selfBegin, selfEnd, codeBegin, codeEnd, sources, 8);
    char note[64];
    std::snprintf(note, sizeof(note), "n=%d", n);
    Check(n == 2, "cm: CollectSources 过滤+去重", note);
    Check(n == 2 && sources[0].pointer == good1 && sources[1].pointer == good2, "cm: CollectSources 保序");
    Check(n == 2 && !std::strcmp(sources[0].name, "r9"), "cm: 第 4 个寄存器参数叫 r9",
          n == 2 ? sources[0].name : "");
    Check(n == 2 && !std::strcmp(sources[1].name, "arg6"), "cm: 第 6 个参数叫 arg6",
          n == 2 ? sources[1].name : "");

    // ScavengeStack：只收 8 对齐、非代码、非自身模块、非栈内的字
    const uintptr_t stackBegin = 0x70000000, stackEnd = 0x70010000;
    const uintptr_t words[8] = {0,
                                good1,
                                stackBegin + 0x800,  // 落在栈自身范围 → 丢
                                0x90000001,          // 未对齐 → 丢
                                codeBegin + 0x80,    // 代码段 → 丢
                                selfBegin + 0x1000,  // 自身模块 → 丢
                                good2,
                                0x90000000};         // 唯一合法的堆指针
    feel::cm::Source scavenged[8] = {};
    const int m = feel::cm::ScavengeStack(words, 8, selfBegin, selfEnd, codeBegin, codeEnd, stackBegin,
                                          stackEnd, scavenged, 8, 6);
    std::snprintf(note, sizeof(note), "m=%d", m);
    Check(m == 3, "cm: ScavengeStack 过滤", note);
    Check(m == 3 && scavenged[0].pointer == good1 && scavenged[2].pointer == 0x90000000,
          "cm: ScavengeStack 保序");
    // 第一个被收下的字是 words[1] → 索引 = startIndex + 1 = 7
    Check(m == 3 && scavenged[0].index == 7 && !std::strcmp(scavenged[0].name, "stack-scan"),
          "cm: ScavengeStack 起号与来源名");
    const int capped = feel::cm::ScavengeStack(words, 8, selfBegin, selfEnd, codeBegin, codeEnd, stackBegin,
                                               stackEnd, scavenged, 1, 6);
    std::snprintf(note, sizeof(note), "capped=%d", capped);
    Check(capped == 1, "cm: ScavengeStack maxOut 截断", note);
}

static void TestEngineBob()
{
    const float zero[3] = {0.0f, 0.0f, 0.0f};
    const float eye[3] = {1.5f, -0.25f, 64.0f};
    float bad[3] = {1.0f, std::nanf(""), 0.5f};
    const float huge[3] = {2.0e4f, 0.0f, 0.0f};
    Check(!feel::ebob::PlausibleVector(zero), "ebob: 全 0 判不可信");
    Check(feel::ebob::PlausibleVector(eye), "ebob: 眼位向量可信");
    Check(!feel::ebob::PlausibleVector(bad), "ebob: NaN 拒绝");
    Check(!feel::ebob::PlausibleVector(huge), "ebob: 超量级拒绝");

    float fwd = 0.0f, side = 0.0f;
    feel::ebob::ProjectHorizontal(1.0f, 0.0f, 0.0f, fwd, side);
    Check(std::fabs(fwd - 1.0f) < 1e-5f && std::fabs(side) < 1e-5f, "ebob: yaw=0 投影到前向");
    feel::ebob::ProjectHorizontal(1.0f, 0.0f, 90.0f, fwd, side);
    Check(std::fabs(fwd) < 1e-4f && std::fabs(side - 1.0f) < 1e-4f, "ebob: yaw=90 投影到左侧");

    // 静止组两帧 0、移动组 ±0.5 → 峰峰值 0 / 1.0
    const float values[4] = {0.0f, 0.0f, 0.5f, -0.5f};
    const float speeds[4] = {0.0f, 5.0f, 200.0f, 240.0f};
    float still = -1.0f, moving = -1.0f;
    feel::ebob::SplitAmplitude(values, speeds, 4, 10.0f, 120.0f, still, moving);
    Check(std::fabs(still) < 1e-6f, "ebob: 静止组峰峰=0");
    Check(std::fabs(moving - 1.0f) < 1e-5f, "ebob: 移动组峰峰=1.0");

    const feel::ebob::Sample idle = feel::ebob::Poll(0.0f, 0.0f);
    Check(!idle.valid, "ebob: 未启动时 Poll 不可信");
    Check(!feel::ebob::Get().hooked, "ebob: 未启动时没有 hook");
    feel::ebob::Stop(); // 幂等
    Check(true, "ebob: Stop 幂等");
}

int wmain()
{
    LogInit(GetModuleHandleW(nullptr));
    std::printf("hook-test / csgo_movement (offline)\n");

    TestPattern();
    TestVmt();
    TestVmtTable();
    TestCallbackStub();
    TestProbeSlots();
    TestCallHook();
    TestMovement();
    TestBone();
    TestCamera();
    TestRecoil();
    TestPrediction();
    TestMath();
    TestBonePose();
    TestViewBob();
    TestAimPunch();
    TestCmdSource();
    TestEngineBob();
    TestEyeOffset();
    TestProbeScan();
    TestUsercmd();
    TestSigBuild();
    TestCalibrator();
    TestApplyCommand();

    std::printf("\nPASS: %d assertions, %d failed\n", g_pass, g_fail);
    return g_fail == 0 ? 0 : 1;
}
