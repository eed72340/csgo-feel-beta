#include "createmove_hook.h"

#include "cmd_source.h"
#include "game_state.h"
#include "hook_engine.h"
#include "hook_targets.h"
#include "log.h"
#include "prediction_hook.h"
#include "view_offset.h"

#include <intrin.h>

#include <atomic>
#include <cstdio>
#include <cstring>

namespace feel::cm
{
namespace
{
std::atomic<bool> g_active{false};
std::atomic<long> g_calls{0};
std::atomic<long> g_detections{0};
Settings g_settings{};
Status g_status{};
uintptr_t g_function = 0;
uintptr_t g_vtable = 0;
int g_slot = -1;
void* g_original = nullptr;

using DetourFn = void (*)(void*, void*, void*, void*, void*);
DetourFn g_originalFn = nullptr;

std::string Trim(const std::string& text)
{
    size_t begin = 0;
    size_t end = text.size();
    while (begin < end && (text[begin] == ' ' || text[begin] == '\t' || text[begin] == '\r')) ++begin;
    while (end > begin && (text[end - 1] == ' ' || text[end - 1] == '\t' || text[end - 1] == '\r')) --end;
    return text.substr(begin, end - begin);
}

// 从 csgo_feel.sig.ini 里取 createmove_sig。
bool ReadSignature(const std::wstring& directory, std::string& signature)
{
    signature.clear();
    if (directory.empty()) return false;
    const std::wstring path = directory + L"\\csgo_feel.sig.ini";
    FILE* file = nullptr;
    if (_wfopen_s(&file, path.c_str(), L"rb") || !file) return false;
    char line[512];
    while (std::fgets(line, sizeof(line), file))
    {
        std::string text = Trim(line);
        if (text.empty() || text[0] == '#') continue;
        const size_t equal = text.find('=');
        if (equal == std::string::npos) continue;
        const std::string key = Trim(text.substr(0, equal));
        if (key != "createmove_sig") continue;
        signature = Trim(text.substr(equal + 1));
        break;
    }
    std::fclose(file);
    return !signature.empty();
}

// ---- detour 运行时状态 -------------------------------------------------
// 上一版只拿 a1/a2/a3 自证，三个都不中就当帧放行、detections 永远停在 0：
// 这是「静默不施加」，现场看不出任何原因。这一版把候选来源扩到「4 个寄存器参数 +
// 2 个栈参数 + CreateMove 栈帧拾荒」，命中后缓存指针走快路径，零命中则大声报警。

std::atomic<uintptr_t> g_cached{0};   // 上一帧命中的 CUserCmd*
std::atomic<int> g_cachedSource{-1};  // 它来自哪个候选
std::atomic<long> g_misses{0};        // 连续零命中帧数（命中即清零）
std::atomic<int> g_lastSource{-1};
std::atomic<bool> g_warned{false};

constexpr int kMaxSources = 16;

// 自身模块范围：用 FROM_ADDRESS 反查，不依赖文件名（DLL 可能被改名）。
void ComputeSelfRange(uintptr_t& begin, uintptr_t& end)
{
    begin = 0;
    end = 0;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_PIN,
                            reinterpret_cast<LPCWSTR>(&ComputeSelfRange), &self) ||
        !self)
    {
        return;
    }
    auto* dos = reinterpret_cast<IMAGE_DOS_HEADER*>(self);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) return;
    auto* nt = reinterpret_cast<IMAGE_NT_HEADERS64*>(reinterpret_cast<uint8_t*>(self) + dos->e_lfanew);
    if (nt->Signature != IMAGE_NT_SIGNATURE) return;
    begin = reinterpret_cast<uintptr_t>(self);
    end = begin + nt->OptionalHeader.SizeOfImage;
}

// 参考角：本 tick 从本地 pawn 读到的 eyeAngles。读不到就没法自证。
bool ReadReferenceAngles(float& pitch, float& yaw)
{
    const uintptr_t pawn = GameStatePawn();
    if (!pawn) return false;
    float angles[3] = {};
    // 偏移用运行时解析值：写死会在 build 更新后读到别的字段（且不报错）。
    if (!hook::ReadBytes(pawn + GameStateOffsets().eyeAngles, angles, sizeof(angles))) return false;
    if (!(angles[0] == angles[0]) || !(angles[1] == angles[1])) return false; // NaN
    pitch = angles[0];
    yaw = angles[1];
    return true;
}

// 在一批候选里找 CUserCmd：先 1° 容差，再放宽到 3°
// （CreateMove 有可能早于 pawn 的 eyeAngles 回写，那一帧会略偏）。
int FindCommand(const Source* sources, int count, float refPitch, float refYaw, ucmd::Layout& layout)
{
    for (int pass = 0; pass < 2; ++pass)
    {
        const float tolerance = pass == 0 ? 1.0f : 3.0f;
        for (int i = 0; i < count; ++i)
        {
            if (ucmd::DetectFromPointer(sources[i].pointer, 0x200, refPitch, refYaw, layout, tolerance))
            {
                return i;
            }
        }
    }
    return -1;
}

// 零命中告警：静默失败是最难查的 bug，所以 240 帧后大声说出来（只报一次）。
void WarnIfSilent(long calls, long misses)
{
    if (misses < 240) return;
    if (g_warned.exchange(true)) return;
    Log("[cm] 警告：%ld 帧调用、0 次命中 —— 参数与栈拾荒里都没有可自证的 CUserCmd。"
        "applyView=%d applyMove=%d；请先跑 sig-lab --verify 确认签名指向的是 CreateMove。",
        calls, g_settings.applyView ? 1 : 0, g_settings.applyMove ? 1 : 0);
}

// 真正的 detour：不假设 CUserCmd 的实参位置。
void __fastcall Detour(void* self, void* a1, void* a2, void* a3, void* a4)
{
    const long calls = g_calls.fetch_add(1, std::memory_order_relaxed) + 1;
    bool applied = false;
    int sourceIndex = -1;
    ucmd::Layout layout;

    float refPitch = 0.0f;
    float refYaw = 0.0f;
    if ((g_settings.applyView || g_settings.applyMove) && ReadReferenceAngles(refPitch, refYaw))
    {
        // 1) 快路径：上一帧命中的指针。绝大多数帧在这里结束。
        const uintptr_t cached = g_cached.load(std::memory_order_relaxed);
        if (cached && ucmd::DetectFromPointer(cached, 0x200, refPitch, refYaw, layout, 3.0f))
        {
            sourceIndex = g_cachedSource.load(std::memory_order_relaxed);
            applied = ApplyWithLayout(reinterpret_cast<void*>(cached), 0x200, layout, g_settings);
        }

        // 2) 慢路径：4 个寄存器参数 + 2 个栈参数 + 栈帧拾荒
        if (!applied)
        {
            // frame[0]=返回地址，frame[1..4]=shadow space，frame[5]=arg5，frame[6]=arg6
            uintptr_t* frame = reinterpret_cast<uintptr_t*>(_AddressOfReturnAddress());
            uintptr_t selfBegin = 0;
            uintptr_t selfEnd = 0;
            ComputeSelfRange(selfBegin, selfEnd);
            const hook::Range code = hook::CodeRange();
            const uintptr_t values[6] = {reinterpret_cast<uintptr_t>(a1), reinterpret_cast<uintptr_t>(a2),
                                         reinterpret_cast<uintptr_t>(a3), reinterpret_cast<uintptr_t>(a4),
                                         frame ? frame[5] : 0u, frame ? frame[6] : 0u};
            Source sources[kMaxSources];
            int count = CollectSources(values, 6, selfBegin, selfEnd, code.begin, code.end, sources,
                                       kMaxSources);
            if (frame)
            {
                // CUserCmd* 常常是 CreateMove 自己的局部变量，a1..a4 里根本没有，
                // 所以把它的栈帧当数据扫一遍（只扫 0x1000 字节，成本可接受）。
                const uintptr_t frameBegin = reinterpret_cast<uintptr_t>(frame);
                count += ScavengeStack(frame, 0x200, selfBegin, selfEnd, code.begin, code.end, frameBegin - 0x10,
                                       frameBegin + 0x200 * sizeof(uintptr_t), sources + count,
                                       kMaxSources - count, 6);
            }
            const int hit = FindCommand(sources, count, refPitch, refYaw, layout);
            if (hit >= 0)
            {
                sourceIndex = sources[hit].index;
                applied = ApplyWithLayout(reinterpret_cast<void*>(sources[hit].pointer), 0x200, layout,
                                          g_settings);
                if (applied)
                {
                    g_cached.store(sources[hit].pointer, std::memory_order_relaxed);
                    g_cachedSource.store(sourceIndex, std::memory_order_relaxed);
                    Log("[cm] 命中来源=%s(%d) cmd=%p viewAngles=+0x%X forward=+0x%X side=+0x%X score=%d，共 %d 个候选",
                        sources[hit].name, sourceIndex, reinterpret_cast<void*>(sources[hit].pointer),
                        layout.viewAngles, layout.forwardMove, layout.sideMove, layout.score, count);
                }
            }
        }
    }

    if (applied)
    {
        g_detections.fetch_add(1, std::memory_order_relaxed);
        g_misses.store(0, std::memory_order_relaxed);
        g_lastSource.store(sourceIndex, std::memory_order_relaxed);
        if (g_settings.logEvery)
        {
            Log("[cm] #%ld 施加 viewAngles=+0x%X forward=+0x%X side=+0x%X score=%d", calls, layout.viewAngles,
                layout.forwardMove, layout.sideMove, layout.score);
        }
    }
    else
    {
        WarnIfSilent(calls, g_misses.fetch_add(1, std::memory_order_relaxed) + 1);
    }
    if (g_originalFn) g_originalFn(self, a1, a2, a3, a4);
}
} // namespace

bool ApplyToCommand(void* buffer, size_t bytes, float refPitch, float refYaw, const Settings& settings,
                    ucmd::Layout* outLayout)
{
    if (!buffer || bytes < 0x10) return false;
    ucmd::Layout layout;
    if (!ucmd::Detect(buffer, bytes, refPitch, refYaw, layout)) return false;
    if (outLayout) *outLayout = layout;
    if (!layout.valid) return false;
    return ApplyWithLayout(buffer, bytes, layout, settings);
}

bool ApplyWithLayout(void* buffer, size_t bytes, const ucmd::Layout& layout, const Settings& settings,
                     char* note, size_t noteSize)
{
    if (!buffer || bytes < 0x10 || !layout.valid) return false;

    bool changed = false;
    if (settings.applyView)
    {
        const view::Additive sum = view::Sum();
        if (ucmd::ApplyAngles(buffer, bytes, layout, sum.pitch, sum.yaw, sum.roll)) changed = true;
    }
    if (settings.applyMove)
    {
        // 移动覆盖需要真实状态；这里保守地只在预测层已经量到偏差时启用。
        LocalGameState state{};
        if (GameStateRead(state))
        {
            const pred::Assist assist = pred::Solve(state, settings.applyMove, settings.applyMove, 0.015625f);
            if (assist.active && ucmd::ApplyMove(buffer, bytes, layout, assist.forward, assist.side)) changed = true;
        }
    }
    if (note && noteSize)
    {
        std::snprintf(note, noteSize, "viewAngles=+0x%X forward=+0x%X side=+0x%X score=%d", layout.viewAngles,
                      layout.forwardMove, layout.sideMove, layout.score);
    }
    return changed;
}

bool Start(const std::wstring& directory, const Settings& settings)
{
    Stop();
    g_settings = settings;
    g_status = Status{};
    g_status.source = directory;
    if (!settings.enabled)
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "未启用");
        return false;
    }

    std::string signatureText;
    if (!ReadSignature(directory, signatureText))
    {
        std::snprintf(g_status.message, sizeof(g_status.message),
                      "csgo_feel.sig.ini 里没有 createmove_sig（先跑 sig-lab --auto）");
        Log("[cm] %s", g_status.message);
        return false;
    }
    const hook::Pattern pattern = hook::Pattern::Parse(signatureText.c_str());
    if (!pattern.Valid())
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "createmove_sig 语法无效");
        Log("[cm] %s", g_status.message);
        return false;
    }
    g_status.signatureFound = true;

    const ModuleInfo module = GetModuleInfo("client.dll");
    if (!module.base)
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "client.dll 未加载");
        Log("[cm] %s", g_status.message);
        return false;
    }
    const std::vector<uintptr_t> hits = hook::ScanAll(module, pattern, 4, ".text");
    if (hits.size() != 1)
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "createmove_sig 命中 %zu 处（要求恰好 1 处）",
                      hits.size());
        Log("[cm] %s", g_status.message);
        return false;
    }
    g_function = hits.front();
    g_status.function = g_function;

    const hook::VTableRef reference = hook::FindVTableSlotOf(g_function, 128);
    if (!reference.Valid())
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "找不到指向 0x%llX 的 vtable 槽（不是虚函数？）",
                      static_cast<unsigned long long>(g_function));
        Log("[cm] %s", g_status.message);
        return false;
    }
    g_vtable = reference.vtable;
    g_slot = reference.slot;
    g_status.vtable = g_vtable;
    g_status.slot = g_slot;
    g_status.vtableFound = true;

    void* slotAddress = reinterpret_cast<void*>(g_vtable + static_cast<uintptr_t>(g_slot) * sizeof(void*));
    if (!hook::ReadBytes(reinterpret_cast<uintptr_t>(slotAddress), &g_original, sizeof(g_original)) || !g_original)
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "读不到 vtable[%d] 的原始指针", g_slot);
        Log("[cm] %s", g_status.message);
        return false;
    }
    g_originalFn = reinterpret_cast<DetourFn>(g_original);
    void* detourAddress = reinterpret_cast<void*>(&Detour);
    if (!hook::WriteProtected(slotAddress, &detourAddress, sizeof(detourAddress)))
    {
        std::snprintf(g_status.message, sizeof(g_status.message), "写 vtable[%d] 失败", g_slot);
        Log("[cm] %s", g_status.message);
        return false;
    }

    g_active.store(true);
    hook::NoteHookInstalled(true);
    g_status.hooked = true;
    std::snprintf(g_status.message, sizeof(g_status.message), "已挂钩 CreateMove 0x%llX -> vtable 0x%llX[%d]",
                  static_cast<unsigned long long>(g_function), static_cast<unsigned long long>(g_vtable), g_slot);
    Log("[cm] %s（applyView=%d applyMove=%d）", g_status.message, settings.applyView ? 1 : 0,
        settings.applyMove ? 1 : 0);
    return true;
}

void Stop()
{
    if (g_active.load() && g_vtable && g_slot >= 0 && g_original)
    {
        void* slotAddress = reinterpret_cast<void*>(g_vtable + static_cast<uintptr_t>(g_slot) * sizeof(void*));
        hook::WriteProtected(slotAddress, &g_original, sizeof(g_original));
        hook::NoteHookInstalled(false);
        Log("[cm] 已还原 vtable[%d]", g_slot);
    }
    g_active.store(false);
    g_original = nullptr;
    g_originalFn = nullptr;
    g_vtable = 0;
    g_slot = -1;
    g_function = 0;
    g_status.hooked = false;
}

bool Active() { return g_active.load(); }

Status Get()
{
    g_status.calls = g_calls.load();
    g_status.detections = g_detections.load();
    g_status.misses = g_misses.load();
    g_status.lastSource = g_lastSource.load();
    g_status.warned = g_warned.load();
    return g_status;
}

const char* Status::SourceName(int index)
{
    switch (index)
    {
    case 0: return "rcx";
    case 1: return "rdx";
    case 2: return "r8";
    case 3: return "r9";
    case 4: return "arg5";
    case 5: return "arg6";
    case -1: return "none";
    default: return "stack-scan";
    }
}

const char* Describe(const Status& status)
{
    static char buffer[256];
    std::snprintf(buffer, sizeof(buffer),
                  "sig=%d vtable=%d hooked=%d slot=%d calls=%ld hits=%ld misses=%ld from=%s%s %s",
                  status.signatureFound ? 1 : 0, status.vtableFound ? 1 : 0, status.hooked ? 1 : 0, status.slot,
                  status.calls, status.detections, status.misses, Status::SourceName(status.lastSource),
                  status.warned ? " WARN" : "", status.message);
    return buffer;
}
} // namespace feel::cm
