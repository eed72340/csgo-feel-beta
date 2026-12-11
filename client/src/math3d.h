#pragma once

// math3d.h —— 显式的 3D 数学层（Vec3 / Quat / Mat3 / Mat4 / TRS）。
//
// 为什么自己写而不是继续用散落的 float[3]：
//   切枪要做的是「绕枢轴旋转 + 层级复合」，手写一堆 sin/cos 很容易把顺序搞反。
//   这里把旋转的每一步拆成可单独断言的原语，顺序写死成业界标准（glTF / Blender 同构）：
//     局部变换 L = T(position) * R(quat) * S(scale)
//     世界变换 W = W_parent * L
//     点的变换 p' = W * p   （p 为齐次坐标，w=1）
//   四元数约定：右手系、q = (x,y,z,w)、单位四元数、旋转方向为逆时针（右手法则）。
//   与 Source 的差异只在「Z 轴向上」这一点，这里不掺任何引擎约定。

#include <cmath>

namespace feel::math
{
constexpr float kPi = 3.14159265358979323846f;

inline float Radians(float degrees) { return degrees * (kPi / 180.0f); }
inline float Degrees(float radians) { return radians * (180.0f / kPi); }
inline float Clamp(float v, float lo, float hi) { return v < lo ? lo : (v > hi ? hi : v); }

// ---------------------------------------------------------------- Vec3

struct Vec3
{
    float x = 0.0f, y = 0.0f, z = 0.0f;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return Vec3{a.x + b.x, a.y + b.y, a.z + b.z}; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return Vec3{a.x - b.x, a.y - b.y, a.z - b.z}; }
inline Vec3 operator*(Vec3 a, float s) { return Vec3{a.x * s, a.y * s, a.z * s}; }
inline Vec3 operator*(float s, Vec3 a) { return a * s; }
inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline Vec3 Cross(Vec3 a, Vec3 b)
{
    return Vec3{a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x};
}
inline float Length(Vec3 v) { return std::sqrt(Dot(v, v)); }
inline Vec3 Normalize(Vec3 v)
{
    const float len = Length(v);
    return len > 1.0e-6f ? v * (1.0f / len) : Vec3{0.0f, 0.0f, 0.0f};
}
inline Vec3 Lerp(Vec3 a, Vec3 b, float t) { return a + (b - a) * t; }
inline bool Finite(Vec3 v)
{
    return std::isfinite(v.x) && std::isfinite(v.y) && std::isfinite(v.z) &&
           std::fabs(v.x) < 1.0e6f && std::fabs(v.y) < 1.0e6f && std::fabs(v.z) < 1.0e6f;
}

// ---------------------------------------------------------------- Quat

struct Quat
{
    float x = 0.0f, y = 0.0f, z = 0.0f, w = 1.0f;
};

inline Quat Identity() { return Quat{}; }

inline Quat Normalized(Quat q)
{
    const float len = std::sqrt(q.x * q.x + q.y * q.y + q.z * q.z + q.w * q.w);
    if (len < 1.0e-8f)
    {
        return Identity();
    }
    const float inv = 1.0f / len;
    return Quat{q.x * inv, q.y * inv, q.z * inv, q.w * inv};
}

// 绕单位轴旋转 degrees 度（右手法则，逆时针为正）
inline Quat FromAxisAngle(Vec3 axis, float degrees)
{
    const Vec3 n = Normalize(axis);
    const float half = Radians(degrees) * 0.5f;
    const float s = std::sin(half);
    return Quat{n.x * s, n.y * s, n.z * s, std::cos(half)};
}

// 欧拉角 → 四元数，顺序 Z(yaw) → Y(pitch) → X(roll) 的等价复合：
//   q = q_yaw * q_pitch * q_roll（先做 roll，再做 pitch，最后 yaw）
inline Quat FromEuler(float pitchDeg, float yawDeg, float rollDeg)
{
    const Quat ry = FromAxisAngle(Vec3{0.0f, 0.0f, 1.0f}, yawDeg);
    const Quat rp = FromAxisAngle(Vec3{0.0f, 1.0f, 0.0f}, pitchDeg);
    const Quat rr = FromAxisAngle(Vec3{1.0f, 0.0f, 0.0f}, rollDeg);
    const Quat yp{ry.w * rp.x + ry.x * rp.w + ry.y * rp.z - ry.z * rp.y,
                  ry.w * rp.y - ry.x * rp.z + ry.y * rp.w + ry.z * rp.x,
                  ry.w * rp.z + ry.x * rp.y - ry.y * rp.x + ry.z * rp.w,
                  ry.w * rp.w - ry.x * rp.x - ry.y * rp.y - ry.z * rp.z};
    return Quat{yp.w * rr.x + yp.x * rr.w + yp.y * rr.z - yp.z * rr.y,
                yp.w * rr.y - yp.x * rr.z + yp.y * rr.w + yp.z * rr.x,
                yp.w * rr.z + yp.x * rr.y - yp.y * rr.x + yp.z * rr.w,
                yp.w * rr.w - yp.x * rr.x - yp.y * rr.y - yp.z * rr.z};
}

inline Quat operator*(const Quat& a, const Quat& b)
{
    return Quat{a.w * b.x + a.x * b.w + a.y * b.z - a.z * b.y,
                a.w * b.y - a.x * b.z + a.y * b.w + a.z * b.x,
                a.w * b.z + a.x * b.y - a.y * b.x + a.z * b.w,
                a.w * b.w - a.x * b.x - a.y * b.y - a.z * b.z};
}

inline Vec3 Rotate(const Quat& q, Vec3 v)
{
    // v' = v + 2 * cross(q.xyz, cross(q.xyz, v) + q.w * v)
    const Vec3 axis{q.x, q.y, q.z};
    const Vec3 t = Cross(axis, v) + v * q.w;
    return v + Cross(axis, t) * 2.0f;
}

inline Quat Conjugate(Quat q) { return Quat{-q.x, -q.y, -q.z, q.w}; }

// 球面线性插值（最短弧）。用于「骨骼在两个关键姿势之间过渡」。
inline Quat Slerp(Quat a, Quat b, float t)
{
    float cosHalf = a.x * b.x + a.y * b.y + a.z * b.z + a.w * b.w;
    if (cosHalf < 0.0f)
    {
        b = Quat{-b.x, -b.y, -b.z, -b.w};
        cosHalf = -cosHalf;
    }
    if (cosHalf > 0.9995f)
    {
        return Normalized(Quat{a.x + (b.x - a.x) * t, a.y + (b.y - a.y) * t,
                               a.z + (b.z - a.z) * t, a.w + (b.w - a.w) * t});
    }
    const float half = std::acos(Clamp(cosHalf, -1.0f, 1.0f));
    const float s = std::sin(half);
    const float wa = std::sin((1.0f - t) * half) / s;
    const float wb = std::sin(t * half) / s;
    return Normalized(Quat{a.x * wa + b.x * wb, a.y * wa + b.y * wb,
                           a.z * wa + b.z * wb, a.w * wa + b.w * wb});
}

// ---------------------------------------------------------------- Mat3 / Mat4

struct Mat3
{
    float m[3][3] = {{1, 0, 0}, {0, 1, 0}, {0, 0, 1}};
};

inline Mat3 FromQuat(const Quat& q)
{
    const float xx = q.x * q.x, yy = q.y * q.y, zz = q.z * q.z;
    const float xy = q.x * q.y, xz = q.x * q.z, yz = q.y * q.z;
    const float wx = q.w * q.x, wy = q.w * q.y, wz = q.w * q.z;
    Mat3 r{};
    r.m[0][0] = 1.0f - 2.0f * (yy + zz);
    r.m[0][1] = 2.0f * (xy - wz);
    r.m[0][2] = 2.0f * (xz + wy);
    r.m[1][0] = 2.0f * (xy + wz);
    r.m[1][1] = 1.0f - 2.0f * (xx + zz);
    r.m[1][2] = 2.0f * (yz - wx);
    r.m[2][0] = 2.0f * (xz - wy);
    r.m[2][1] = 2.0f * (yz + wx);
    r.m[2][2] = 1.0f - 2.0f * (xx + yy);
    return r;
}

inline Vec3 Transform(const Mat3& m, Vec3 v)
{
    return Vec3{m.m[0][0] * v.x + m.m[0][1] * v.y + m.m[0][2] * v.z,
                m.m[1][0] * v.x + m.m[1][1] * v.y + m.m[1][2] * v.z,
                m.m[2][0] * v.x + m.m[2][1] * v.y + m.m[2][2] * v.z};
}

struct Mat4
{
    // 行主序：m[row][col]，最后一行为 (0,0,0,1)
    float m[4][4] = {{1, 0, 0, 0}, {0, 1, 0, 0}, {0, 0, 1, 0}, {0, 0, 0, 1}};
};

inline Mat4 Identity4() { return Mat4{}; }

inline Mat4 operator*(const Mat4& a, const Mat4& b)
{
    Mat4 r{};
    for (int i = 0; i < 4; ++i)
    {
        for (int j = 0; j < 4; ++j)
        {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
            {
                sum += a.m[i][k] * b.m[k][j];
            }
            r.m[i][j] = sum;
        }
    }
    return r;
}

inline Vec3 TransformPoint(const Mat4& a, Vec3 p)
{
    return Vec3{a.m[0][0] * p.x + a.m[0][1] * p.y + a.m[0][2] * p.z + a.m[0][3],
                a.m[1][0] * p.x + a.m[1][1] * p.y + a.m[1][2] * p.z + a.m[1][3],
                a.m[2][0] * p.x + a.m[2][1] * p.y + a.m[2][2] * p.z + a.m[2][3]};
}

inline Vec3 TransformVector(const Mat4& a, Vec3 v)
{
    return Vec3{a.m[0][0] * v.x + a.m[0][1] * v.y + a.m[0][2] * v.z,
                a.m[1][0] * v.x + a.m[1][1] * v.y + a.m[1][2] * v.z,
                a.m[2][0] * v.x + a.m[2][1] * v.y + a.m[2][2] * v.z};
}

// L = T * R * S
inline Mat4 FromTRS(Vec3 position, const Quat& rotation, Vec3 scale)
{
    const Mat3 r = FromQuat(rotation);
    Mat4 out{};
    for (int i = 0; i < 3; ++i)
    {
        out.m[i][0] = r.m[i][0] * scale.x;
        out.m[i][1] = r.m[i][1] * scale.y;
        out.m[i][2] = r.m[i][2] * scale.z;
        out.m[i][3] = i == 0 ? position.x : (i == 1 ? position.y : position.z);
    }
    return out;
}

// 刚体矩阵求逆：R^T 与 -R^T*t（只对无缩放的 TRS 成立，骨骼矩阵满足）
inline Mat4 InverseRigid(const Mat4& a)
{
    Mat4 out{};
    for (int i = 0; i < 3; ++i)
    {
        for (int j = 0; j < 3; ++j)
        {
            out.m[i][j] = a.m[j][i];
        }
    }
    const Vec3 t{a.m[0][3], a.m[1][3], a.m[2][3]};
    const Vec3 inv{-Dot(Vec3{out.m[0][0], out.m[0][1], out.m[0][2]}, t),
                   -Dot(Vec3{out.m[1][0], out.m[1][1], out.m[1][2]}, t),
                   -Dot(Vec3{out.m[2][0], out.m[2][1], out.m[2][2]}, t)};
    out.m[0][3] = inv.x;
    out.m[1][3] = inv.y;
    out.m[2][3] = inv.z;
    return out;
}

// 平移矩阵
inline Mat4 Translation(Vec3 t)
{
    Mat4 out{};
    out.m[0][3] = t.x;
    out.m[1][3] = t.y;
    out.m[2][3] = t.z;
    return out;
}

// 绕任意枢轴旋转：P(pivot) * R * P(-pivot)
inline Mat4 RotationAboutPivot(const Quat& q, Vec3 pivot)
{
    return Translation(pivot) * FromTRS(Vec3{}, q, Vec3{1, 1, 1}) * Translation(pivot * -1.0f);
}

} // namespace feel::math
