#pragma once

// bone_pose.h —— 骨骼姿势的层级数学（切枪旋转的真正实现）。
//
// 三个概念要分清，混了就一定会写错：
//   1. local：骨骼相对父骨的变换（位置/旋转/缩放），这是动画曲线的输出；
//   2. world：world = world_parent * local，逐级相乘（父骨动，子骨跟着动）；
//   3. delta：一次「额外」旋转，可以是世界空间（绕枢轴）或局部空间（绕自身轴）。
//
// 切枪的正确做法是第 3 类里的「世界空间绕枢轴旋转」，但**每根骨的权重不同**：
// 靠近握把的骨骼几乎不动，枪口/刀尖跟随最多 —— 这才会出现「甩出去再收回」的弯曲感，
// 而不是整把枪像一块铁板一样刚性自转。

#include <vector>

#include "math3d.h"

namespace feel::bone
{
struct BoneXform
{
    math::Vec3 position{};
    math::Quat rotation{};
    float scale = 1.0f;
};

math::Mat4 ToMatrix(const BoneXform& xform);

struct Pose
{
    std::vector<BoneXform> local;
    std::vector<int> parent; // -1 = 根
    std::vector<math::Mat4> world;

    void Resize(int count);
    void ComputeWorld();
    math::Vec3 WorldPosition(int index) const;
    bool Valid() const { return !local.empty() && local.size() == parent.size(); }
};

// 在骨骼自身局部空间追加旋转：q' = q_local * delta（右乘 = 局部轴）
void RotateLocal(Pose& pose, int bone, const math::Quat& deltaLocal);

// 绕世界枢轴做刚体旋转，权重按骨骼序号衰减（0 = 不动，1 = 完全跟随）
void RotateAboutPivot(Pose& pose, const math::Quat& delta, math::Vec3 pivot, float weight);

// CS:GO ACT_VM_DRAW 曲线：t=0 与 t=1 严格 0，t≈0.25 取到 -1
float DrawShape(float t);

// 权重衰减：靠近根（序号小）几乎不动，末端跟随最多。
// 这是「骨架弯曲」与「整体自转」的唯一区别。
float Falloff(int boneIndex, int boneCount, float bendStrength);

struct DrawCurve
{
    float amountDeg = 38.0f;  // 主旋转（roll，绕视线轴）
    float pitchDeg = 13.0f;   // 副旋转（枪口抬起）
    float yawDeg = 6.0f;      // 水平摆动，让动作不是纯平面
    float dropUnits = 9.0f;   // 下沉（世界单位，由调用方施加到枢轴）
    float bendStrength = 0.55f; // 0 = 整块刚性旋转，1 = 强弯曲
};

// 单根骨在权重 w 下的 delta（世界空间，右手系）
math::Quat DrawDelta(float weight, const DrawCurve& curve, int boneIndex, int boneCount);

} // namespace feel::bone
