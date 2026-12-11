#include "bone_pose.h"

namespace feel::bone
{
using math::Mat4;
using math::Quat;
using math::Vec3;

Mat4 ToMatrix(const BoneXform& xform)
{
    const Vec3 scale{xform.scale, xform.scale, xform.scale};
    return math::FromTRS(xform.position, xform.rotation, scale);
}

void Pose::Resize(int count)
{
    if (count < 0)
    {
        count = 0;
    }
    local.assign(static_cast<size_t>(count), BoneXform{});
    parent.assign(static_cast<size_t>(count), -1);
    world.assign(static_cast<size_t>(count), Mat4{});
}

void Pose::ComputeWorld()
{
    world.assign(local.size(), Mat4{});
    for (size_t i = 0; i < local.size(); ++i)
    {
        const Mat4 l = ToMatrix(local[i]);
        const int p = parent[i];
        if (p >= 0 && static_cast<size_t>(p) < i)
        {
            world[i] = world[static_cast<size_t>(p)] * l;
        }
        else
        {
            world[i] = l; // 根，或父骨序号在自身之后（非法层级 -> 当根处理，不猜）
        }
    }
}

Vec3 Pose::WorldPosition(int index) const
{
    if (index < 0 || static_cast<size_t>(index) >= world.size())
    {
        return Vec3{};
    }
    const Mat4& w = world[static_cast<size_t>(index)];
    return Vec3{w.m[0][3], w.m[1][3], w.m[2][3]};
}

void RotateLocal(Pose& pose, int bone, const Quat& deltaLocal)
{
    if (bone < 0 || static_cast<size_t>(bone) >= pose.local.size())
    {
        return;
    }
    BoneXform& x = pose.local[static_cast<size_t>(bone)];
    x.rotation = math::Normalized(x.rotation * deltaLocal);
}

void RotateAboutPivot(Pose& pose, const Quat& delta, Vec3 pivot, float weight)
{
    if (weight <= 0.0f)
    {
        return;
    }
    const Quat scaled = math::Normalized(math::Slerp(math::Identity(), delta, math::Clamp(weight, 0.0f, 1.0f)));
    for (size_t i = 0; i < pose.world.size(); ++i)
    {
        Mat4& w = pose.world[i];
        const Vec3 p{w.m[0][3], w.m[1][3], w.m[2][3]};
        const Vec3 rotated = math::TransformPoint(math::RotationAboutPivot(scaled, pivot), p);

        // 基向量跟着转；位置用绕枢轴的结果
        Vec3 bx{w.m[0][0], w.m[0][1], w.m[0][2]};
        Vec3 by{w.m[1][0], w.m[1][1], w.m[1][2]};
        Vec3 bz{w.m[2][0], w.m[2][1], w.m[2][2]};
        bx = math::Rotate(scaled, bx);
        by = math::Rotate(scaled, by);
        bz = math::Rotate(scaled, bz);
        w.m[0][0] = bx.x; w.m[0][1] = bx.y; w.m[0][2] = bx.z;
        w.m[1][0] = by.x; w.m[1][1] = by.y; w.m[1][2] = by.z;
        w.m[2][0] = bz.x; w.m[2][1] = bz.y; w.m[2][2] = bz.z;
        w.m[0][3] = rotated.x;
        w.m[1][3] = rotated.y;
        w.m[2][3] = rotated.z;
    }
}

float DrawShape(float t)
{
    if (t <= 0.0f || t >= 1.0f)
    {
        return 0.0f;
    }
    return -(std::exp(-2.0f * t) * std::sin(2.0f * math::kPi * t)) / 0.6065307f;
}

float Falloff(int boneIndex, int boneCount, float bendStrength)
{
    if (boneCount <= 1 || boneIndex < 0)
    {
        return 1.0f;
    }
    // 线性梯度 0..1，再按 bendStrength 插值到「全刚性」
    const float t = static_cast<float>(boneIndex) / static_cast<float>(boneCount - 1);
    const float curved = t;
    return math::Clamp(1.0f - (1.0f - curved) * math::Clamp(bendStrength, 0.0f, 1.0f), 0.0f, 1.0f);
}

Quat DrawDelta(float weight, const DrawCurve& curve, int boneIndex, int boneCount)
{
    const float w = math::Clamp(weight, 0.0f, 1.0f);
    if (w <= 0.0f)
    {
        return math::Identity();
    }
    const float fall = Falloff(boneIndex, boneCount, curve.bendStrength);

    // 第 1 步：绕视线轴（roll）—— 刀/枪「翻腕」的主要成分
    const Quat roll = math::FromAxisAngle(Vec3{1.0f, 0.0f, 0.0f}, -curve.amountDeg * w * fall);
    // 第 2 步：枪口抬起（pitch）—— 让动作有前后感
    const Quat pitch = math::FromAxisAngle(Vec3{0.0f, 1.0f, 0.0f}, curve.pitchDeg * w * fall * 0.5f);
    // 第 3 步：轻微 yaw —— 离开纯平面，避免看起来像 2D 贴图在转
    const Quat yaw = math::FromAxisAngle(Vec3{0.0f, 0.0f, 1.0f}, curve.yawDeg * w * fall);
    return math::Normalized(roll * pitch * yaw);
}

} // namespace feel::bone
