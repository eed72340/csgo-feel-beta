#include "usercmd_probe.h"

#include "hook_engine.h"
#include "log.h"

#include <cmath>
#include <cstdio>
#include <cstring>

namespace feel::ucmd
{
namespace
{
constexpr float kMoveLimit = 450.5f; // usercmd 的 forward/side/up 是「速度单位」，上限 450

bool Finite(float v) { return std::isfinite(v); }
} // namespace

float AngleDelta(float a, float b)
{
    float d = a - b;
    while (d > 180.0f) d -= 360.0f;
    while (d < -180.0f) d += 360.0f;
    return d;
}

bool Detect(const void* buffer, size_t bytes, float refPitch, float refYaw, Layout& out,
            float tolerance)
{
    out = Layout{};
    if (!buffer || bytes < 24 || !Finite(refPitch) || !Finite(refYaw)) return false;

    const auto* raw = static_cast<const float*>(buffer);
    const size_t floats = bytes / 4;

    int angleIndex = -1;
    for (size_t i = 0; i + 2 < floats; ++i)
    {
        const float pitch = raw[i];
        const float yaw = raw[i + 1];
        const float roll = raw[i + 2];
        if (!Finite(pitch) || !Finite(yaw) || !Finite(roll)) continue;
        if (std::fabs(roll) > 1.0f) continue;
        if (std::fabs(pitch - refPitch) > tolerance) continue;
        if (std::fabs(AngleDelta(yaw, refYaw)) > tolerance) continue;
        angleIndex = static_cast<int>(i);
        break; // 第一组自证通过的就是它：角度是本 tick 唯一值，不会重复
    }
    if (angleIndex < 0) return false;

    out.viewAngles = angleIndex * 4;
    out.score = 1;

    // Source 系字段顺序：viewAngles 之后紧跟 forwardMove / sideMove / upMove。
    const size_t moveIndex = static_cast<size_t>(angleIndex) + 3;
    if (moveIndex + 2 < floats)
    {
        const float forward = raw[moveIndex];
        const float side = raw[moveIndex + 1];
        const float up = raw[moveIndex + 2];
        if (Finite(forward) && Finite(side) && Finite(up) && std::fabs(forward) <= kMoveLimit &&
            std::fabs(side) <= kMoveLimit && std::fabs(up) <= kMoveLimit)
        {
            out.forwardMove = static_cast<int>(moveIndex) * 4;
            out.sideMove = static_cast<int>(moveIndex + 1) * 4;
            out.upMove = static_cast<int>(moveIndex + 2) * 4;
            out.score += 2; // 三个移动量也合理，可信度更高
        }
    }

    out.valid = true;
    char text[192]{};
    std::snprintf(text, sizeof(text),
                  "viewAngles=0x%X forward=0x%X side=0x%X up=0x%X score=%d", out.viewAngles,
                  out.forwardMove, out.sideMove, out.upMove, out.score);
    out.evidence = text;
    return true;
}

bool DetectFromPointer(uintptr_t pointer, size_t bytes, float refPitch, float refYaw, Layout& out,
                       float tolerance)
{
    out = Layout{};
    if (!pointer || bytes == 0) return false;
    std::vector<uint8_t> buffer(bytes);
    if (!hook::ReadBytes(pointer, buffer.data(), buffer.size())) return false;
    return Detect(buffer.data(), buffer.size(), refPitch, refYaw, out, tolerance);
}

bool SaveLayout(const std::wstring& directory, const Layout& layout)
{
    if (directory.empty() || !layout.valid) return false;
    const std::wstring path = directory + L"\\csgo_feel.usercmd.ini";
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"wb") || !file) return false;
    std::fprintf(file, "# 由 usercmd_probe 的数值自证标定，可删\n");
    std::fprintf(file, "usercmd_viewangles = %d\n", layout.viewAngles);
    std::fprintf(file, "usercmd_forward = %d\n", layout.forwardMove);
    std::fprintf(file, "usercmd_side = %d\n", layout.sideMove);
    std::fprintf(file, "usercmd_up = %d\n", layout.upMove);
    std::fclose(file);
    return true;
}

bool ApplyAngles(void* buffer, size_t bytes, const Layout& layout, float dPitch, float dYaw, float dRoll)
{
    if (!buffer || !layout.valid || layout.viewAngles < 0) return false;
    if (dPitch == 0.0f && dYaw == 0.0f && dRoll == 0.0f) return false;
    const size_t at = static_cast<size_t>(layout.viewAngles);
    if (at + 3 * sizeof(float) > bytes) return false;
    float angles[3] = {};
    std::memcpy(angles, static_cast<uint8_t*>(buffer) + at, sizeof(angles));
    float pitch = angles[0] + dPitch;
    float yaw = angles[1] + dYaw;
    float roll = angles[2] + dRoll;
    // Source 的 QAngle 约定：pitch 上负下正，yaw 左右 ±180，roll ±50
    if (pitch > 89.0f) pitch = 89.0f;
    if (pitch < -89.0f) pitch = -89.0f;
    while (yaw > 180.0f) yaw -= 360.0f;
    while (yaw < -180.0f) yaw += 360.0f;
    if (roll > 50.0f) roll = 50.0f;
    if (roll < -50.0f) roll = -50.0f;
    angles[0] = pitch;
    angles[1] = yaw;
    angles[2] = roll;
    std::memcpy(static_cast<uint8_t*>(buffer) + at, angles, sizeof(angles));
    return true;
}

bool ApplyMove(void* buffer, size_t bytes, const Layout& layout, float forward, float side)
{
    if (!buffer || !layout.valid || layout.forwardMove < 0 || layout.sideMove < 0) return false;
    const size_t forwardAt = static_cast<size_t>(layout.forwardMove);
    const size_t sideAt = static_cast<size_t>(layout.sideMove);
    if (forwardAt + sizeof(float) > bytes || sideAt + sizeof(float) > bytes) return false;
    // usercmd 的幅度上限是 450（不是 250）；超出会被引擎截断
    if (forward > 450.0f) forward = 450.0f;
    if (forward < -450.0f) forward = -450.0f;
    if (side > 450.0f) side = 450.0f;
    if (side < -450.0f) side = -450.0f;
    std::memcpy(static_cast<uint8_t*>(buffer) + forwardAt, &forward, sizeof(float));
    std::memcpy(static_cast<uint8_t*>(buffer) + sideAt, &side, sizeof(float));
    return true;
}

bool LoadLayout(const std::wstring& directory, Layout& layout)
{
    layout = Layout{};
    if (directory.empty()) return false;
    const std::wstring path = directory + L"\\csgo_feel.usercmd.ini";
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"rb") || !file) return false;
    char line[256]{};
    while (std::fgets(line, sizeof(line), file))
    {
        int value = -1;
        char key[64]{};
        if (sscanf_s(line, " %63[^= ] = %d", key, static_cast<unsigned>(sizeof(key)), &value) != 2)
            continue;
        if (!std::strcmp(key, "usercmd_viewangles")) layout.viewAngles = value;
        else if (!std::strcmp(key, "usercmd_forward")) layout.forwardMove = value;
        else if (!std::strcmp(key, "usercmd_side")) layout.sideMove = value;
        else if (!std::strcmp(key, "usercmd_up")) layout.upMove = value;
    }
    std::fclose(file);
    layout.valid = layout.viewAngles >= 0;
    return layout.valid;
}

const char* Describe(const Layout& layout)
{
    static thread_local char text[192];
    std::snprintf(text, sizeof(text), "viewAngles=0x%X forward=0x%X side=0x%X up=0x%X score=%d%s",
                  layout.viewAngles, layout.forwardMove, layout.sideMove, layout.upMove, layout.score,
                  layout.valid ? "" : "(未标定)");
    return text;
}

} // namespace feel::ucmd
