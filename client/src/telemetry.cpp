#define NOMINMAX
#include <windows.h>
#include <cmath>
#include <cstring>
#include "telemetry.h"
namespace feel {
namespace {
HANDLE file = nullptr;
const uint8_t* view = nullptr;
size_t mappedSize = 0;

// 快照复用。
//
// 服务端每 tick（64/s）发布一次，sequence 每次 +2；客户端却是 2ms 轮询（500/s）。
// 也就是说 500 次读取里有 470 多次读到的还是同一份数据，却每次都重新拷一遍
// 160 字节、再跑十几项 isfinite 校验。
//
// 这里缓存**上一次校验通过**的快照。命中条件是「共享内存里的每一个字节都和
// 上次校验通过时一模一样」——用 memcmp 逐字节比，而不是只看 sequence。
//
// 为什么不用 sequence 当唯一判据：sequence 只保证「服务端发布时内容会变」，
// 它并不保证「内容变了 sequence 就一定变」。一旦服务端（或别的写者）改了 payload
// 却漏了 sequence，客户端就会拿旧快照盖住新数据，等于绕过了一整轮校验。
// 逐字节比对没有这个漏洞：只要有一个字节变了，就退回完整校验路径。
// 代价是每次命中多一次 160 字节 memcmp（几条 SIMD 指令），远便宜于重新校验。
//
// 另外，服务端发布期间 sequence 是奇数，命中前先挡掉这一帧（写了一半的数据
// 不可能被判为「与缓存一致」，但先挡掉更省事）。
//
// 注意：失败时不刷新缓存。服务端把内容改坏时，下一次完整读会重新发现并丢弃
// 这份数据，行为与优化前一致。
Telemetry g_cached{};
uint8_t g_cachedRaw[sizeof(Telemetry)]{};
bool g_cachedValid = false;
}
bool ReadTelemetry(Telemetry& value) {
    if (!file) {
        file = OpenFileMappingW(FILE_MAP_READ, FALSE, L"Local\\csgo_feel_telemetry_v1");
        if (!file) return false;
    }
    if (!view) {
        // 优先按 v5 的 192 字节映射；老服务端只开了 160/144/128 字节，逐级退回并补默认值。
        const size_t sizes[] = { sizeof(Telemetry), 160, 144, 128 };
        for (size_t size : sizes) {
            view = static_cast<const uint8_t*>(MapViewOfFile(file, FILE_MAP_READ, 0, 0, size));
            if (view) { mappedSize = size; break; }
        }
    }
    if (!view) return false;

    // ---- 快路径：共享内存一个字节都没变 → 直接复用上次校验通过的结果
    const volatile uint32_t* head = reinterpret_cast<const volatile uint32_t*>(view);
    const uint32_t seqBefore = head[2];
    if (g_cachedValid && !(seqBefore & 1u)) {
        if (std::memcmp(view, g_cachedRaw, mappedSize) == 0) {
            const uint64_t nowFast = GetTickCount64();
            if (g_cached.tick <= nowFast && nowFast - g_cached.tick < 250) {
                value = g_cached;
                return true;
            }
            // 过期：落到慢路径重新读一次，顺便把缓存刷成新的。
        }
    }

    for (int retry = 0; retry < 3; ++retry) {
        auto seq = reinterpret_cast<const volatile Telemetry*>(view)->sequence;
        if (seq & 1) continue;
        MemoryBarrier();
        // 先把原始字节抓到本地，再由这一份字节同时派生出 snap 和缓存。
        // 分两次 memcpy 的话，服务端正好在中间发布，就会出现
        // 「snap 是旧的、g_cachedRaw 是新的」这种自相矛盾的缓存。
        uint8_t raw[sizeof(Telemetry)];
        std::memcpy(raw, view, mappedSize);
        MemoryBarrier();
        if (seq != reinterpret_cast<const volatile Telemetry*>(view)->sequence) continue;

        Telemetry snap{};
        std::memcpy(&snap, raw, mappedSize);

        // 默认值覆盖「老服务端没有对应段」以及更老版本的情况。
        if (mappedSize < sizeof(Telemetry) || snap.version < 3) {
            snap.bobUp = 0.5f;
            snap.bobFlags = kBobParams;
            snap.reserved3 = 0;
            snap.reserved4 = 0;
        }
        if (mappedSize < sizeof(Telemetry) || snap.version < 4) {
            snap.weaponClass = 0;
            snap.weaponFlags = 0;
            snap.fireTick = 0;
            snap.nextAttackDt = 0.0f;
        }
        if (mappedSize < sizeof(Telemetry) || snap.version < 5) {
            snap.deployRemaining = 0.0f;
            snap.cycleTime = 0.0f;
            snap.animHash = 0;
            snap.switchFlags = 0;
            snap.reserved5 = snap.reserved6 = snap.reserved7 = snap.reserved8 = 0;
        }

        const auto now = GetTickCount64();
        if (!(snap.magic == 0x544C4546u && snap.version >= 1 && snap.version <= 5 &&
              snap.sequence == seq && snap.tick <= now && now - snap.tick < 250 &&
              snap.alive && std::isfinite(snap.vx) && std::isfinite(snap.vy) &&
              std::isfinite(snap.vz) && std::isfinite(snap.yaw) &&
              std::isfinite(snap.lower) && std::isfinite(snap.lat) &&
              std::isfinite(snap.vert) && std::isfinite(snap.cycle) &&
              std::isfinite(snap.shiftLeft) && std::isfinite(snap.shiftRight) &&
              std::fabs(snap.vx) < 10000 && std::fabs(snap.vy) < 10000))
            continue;

        if (snap.version >= 2) {
            // 动画参数同样要求是有限值，否则宁可这一帧不播，也不要写进枪模。
            if (!std::isfinite(snap.qieqiangAmount) || !std::isfinite(snap.qieqiangTime) ||
                !std::isfinite(snap.recoilScale) || !std::isfinite(snap.punchDecay))
                continue;
            // 有真实后坐数据时必须是有限值；没有就把两个角清零，别让上一帧的残值参与计算。
            if (snap.punchFlags & kPunchLive) {
                if (!std::isfinite(snap.punchPitch) || !std::isfinite(snap.punchYaw))
                    continue;
            } else {
                snap.punchPitch = 0.0f;
                snap.punchYaw = 0.0f;
            }
        } else {
            // v1 服务端：没有动画段，显式清零，避免结构体里残留上一帧的值。
            snap.qieqiangAmount = 0.0f;
            snap.qieqiangTime = 0.0f;
            snap.animFlags = 0;
            snap.fireSeq = 0;
            snap.switchSeq = 0;
            snap.recoilScale = 0.0f;
            snap.punchDecay = 18.0f;
            snap.punchPitch = 0.0f;
            snap.punchYaw = 0.0f;
            snap.punchFlags = 0;
        }

        if (snap.version >= 3) {
            if (!std::isfinite(snap.bobUp))
                continue;
        }

        if (snap.version >= 4) {
            // 冷却只用于门控；非有限值或离谱值宁可这一帧不预测，也不要把枪模推飞。
            if (!std::isfinite(snap.nextAttackDt) || snap.nextAttackDt < 0.0f || snap.nextAttackDt > 5.0f)
                continue;
        }

        if (snap.version >= 5) {
            if (!std::isfinite(snap.deployRemaining) || snap.deployRemaining < 0.0f || snap.deployRemaining > 5.0f)
                continue;
            if (!std::isfinite(snap.cycleTime) || snap.cycleTime < 0.0f || snap.cycleTime > 2.0f)
                continue;
        }

        value = snap;
        g_cached = snap;
        std::memcpy(g_cachedRaw, raw, mappedSize);
        g_cachedValid = true;
        return true;
    }
    return false;
}
void CloseTelemetry() {
    if (view) UnmapViewOfFile(view);
    if (file) CloseHandle(file);
    view = nullptr; file = nullptr; mappedSize = 0;
    g_cachedValid = false;
}
}
