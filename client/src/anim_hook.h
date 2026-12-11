#pragma once

// anim_hook.h —— 第一人称武器「骨骼级」覆盖（namespace feel::bone）。
//
// 为什么必须动骨骼：
//   CS:GO 的切枪（ACT_VM_DRAW）里枪模会绕自身轴旋转 90° 以上（录屏实测：刀尖从右下 →
//   水平 → 竖直向上），而 viewmodel_offset_x/y/z 只能平移，数学上做不出旋转；
//   viewmodel_fov 只改投影矩阵。唯一能做出旋转的地方是骨架的骨矩阵本身。
//
// 做法：
//   1. 找到 viewmodel 的骨骼数组（CTransform: Vector + Quat，或 matrix3x4 两种布局都支持）
//   2. 用 quat 模长 / 基向量长度做「这确实是骨架」的校验，校验不过绝不写
//   3. 按 ACT_VM_DRAW 的时长推进曲线，对每根骨骼做绕枢轴的旋转（位置 + 四元数同时转）
//
// 还没解决的一步（诚实记录）：写骨骼必须发生在「动画求值之后、渲染提交之前」。
// 在 Present 里写无效（那时 GPU 已经拿到本帧骨骼）。所以这里提供 ProbeSlots：
// 对指定对象 vtable 的若干槽装「只计数、原样转发」的跳板，统计每帧被调用一次的槽，
// 把槽号写进日志；确认后用 slot=N 变成真 hook。没有确认就 fail-closed 不写内存。

#include <cstdint>
#include <string>
#include <vector>

namespace feel::bone
{
enum class Layout
{
    Unknown = 0,
    Transform32,  // Vector(12) + pad(4) + Quat(16) = 32：CS2 对齐布局
    Transform28,  // Vector(12) + Quat(16) = 28
    Matrix3x4,    // 12 float：三行 (x,y,z,translation)
};

struct Skeleton
{
    uintptr_t bones = 0;
    int count = 0;
    Layout layout = Layout::Unknown;
    std::string evidence;

    bool Valid() const { return bones != 0 && count > 0 && layout != Layout::Unknown; }
};

// 校验候选地址是否为骨骼数组；boneCountHint 只做上限约束。
Skeleton Detect(uintptr_t candidate, int boneCountHint = 128);

struct Rotation
{
    float pitchDeg = 0;
    float yawDeg = 0;
    float rollDeg = 0;
};

// 绕 pivot 旋转每根骨骼：位置刚体变换 + 四元数左乘。返回写过的骨骼数。
int Rotate(const Skeleton& skeleton, const Rotation& rotation, const float pivot[3]);

struct Settings
{
    bool enabled = false;
    bool rotate = true;
    bool translate = true;

    // anim_write：确认槽号后是否安装常驻写跳板。默认 0 = 只探测不写，
    // 这样第一次跑 ProbeSlots 时不会因为槽选错而改坏骨骼。
    bool writeEnabled = false;
    // anim_debug：打印探针/写点细节。
    bool debug = false;

    float amountDeg = 38.0f; // CS:GO 刀 DRAW 途中实测约 38° 量级
    float duration = 1.13f;
    float dropUnits = 9.0f;  // 下沉量（世界单位）
    // 弯曲强度：0 = 整块骨架刚性自转（像一块铁板），1 = 只转末端（像甩鞭子）。
    // 真实切枪在两者之间：靠握把的骨骼几乎不动，枪口/刀尖跟随最多。
    float bendStrength = 0.55f;

    int slot = -1;           // 已确认的 vtable 槽；-1 = 未确认
    int slotProbeFrames = 30; // anim_slot_frames：探针观察的渲染帧数
    int toggleKey = 0x77;
};

bool Start(const Settings& settings);
void Stop();
bool Active();

// bob_apply 的武器变更回调：按 itemDefIndex 从 weapon_catalog 取 (amount, duration)。
void OnWeaponChanged(int itemDefIndex);

// 把当前握着的骨架交给模块（由发现流程填入）；传空表示放弃本帧。
// owner 是拥有该骨骼数组的对象（用于判断是否需要换写点）。
void SetSkeleton(const Skeleton& skeleton, uintptr_t owner = 0);
const Skeleton& Current();

// 帧推进（手动/测试用）：返回曲线值 0..1（0 = 原位，1 = 最深）。
// 常驻写点安装后由渲染线程驱动，工作线程不应再调用它。
float Tick(float dtSeconds);

// ---------------------------------------------------------------- WritePoint
//
// ProbeSlots 找到「每帧一次」的槽后，用 InstallWritePoint 在该槽上装一段
// ABI 安全的跳板：先原样调用原函数（动画求值），再回调 OnFrame 写骨骼，
// 最后恢复返回值返回。这样骨骼写入发生在动画求值之后、渲染提交之前。
//
// object 必须是对象地址（首字段是 vptr），不是 vtable。
// 返回 true 表示已安装；实际是否写骨骼还取决于 settings.writeEnabled。
bool InstallWritePoint(void** object, int slot);
void DeactivateWritePoints();
bool WritePointActive();

// ---------------------------------------------------------------- SlotProbe
struct SlotProbe
{
    int slot = -1;
    uint64_t calls = 0;
    bool perFrame = false;
};

// 在 object 的 vtable [firstSlot, lastSlot] 上装「只计数、转发原函数」的跳板，
// 观察 frames 个真实渲染帧后回填每个槽的调用次数。
//
// object 必须是**对象地址**（首字段是 vptr），例如 SkeletonHit::owner；
// 不能传 vtable 指针本身。内部用一张 VmtTable 同时改所有槽，结束后只还原一次。
bool ProbeSlots(void** object, int firstSlot, int lastSlot, int frames, std::vector<SlotProbe>& out);

} // namespace feel::bone
