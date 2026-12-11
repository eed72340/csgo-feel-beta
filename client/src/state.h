#pragma once

#include <cstdint>
#include <cstddef>

namespace feel
{
// 客户端 DLL 与服务端插件（CSGOFeel.dll）之间的唯一通道。
//
// 双方都是本机进程，用一段命名共享内存交换「当前该不该播切枪动画」这类瞬时状态，
// 避免依赖 ConVar（客户端 DLL 没有注册 ConVar 的能力）和 ExecuteClientCommand
// （部分服务器会拦截服务端下发的客户端指令）。
//
// 布局必须与 server/FeelLink.cs 的显式布局完全一致：
//   偏移 0  magic        4  version      8  enabled       12 qieqiang
//        16 amount       20 time         24 bob           28 switchSeq
//        32 serverTick   40 serverPid    44 serverBuild
//        48 clientTick   56 clientPid    60 clientFlags
//        64 reqSeq       68 reqCmd       72 reqAck        76 保留
//        80..159  客户端测量回传（!feel test）
//        160..175 服务端测量模式（session / mode）
//        176..191 保留
// 共 192 字节。每个字段只有一个写者，因此不需要加锁。
#pragma pack(push, 8)
struct SharedState
{
    uint32_t magic;           // 'FEEL'，服务端写入；为 0 表示服务端还没上线
    uint32_t version;
    int32_t enabled;          // 总开关
    int32_t qieqiang;         // 切枪动画开关
    float qieqiangAmount;     // 下沉幅度
    float qieqiangTime;       // 回弹时长（秒）
    int32_t bob;              // 预留：服务端视角的晃动开关
    int32_t switchSeq;        // 服务端每检测到一次换枪 +1
    uint64_t serverTick;      // 服务端最后写入时间（GetTickCount64，毫秒）
    uint32_t serverPid;
    uint32_t serverBuild;
    uint64_t clientTick;      // 客户端心跳
    uint32_t clientPid;
    uint32_t clientFlags;     // bit0 窗口子类化已挂上 / bit1 按键识别 / bit2 共享内存可用
    uint32_t reqSeq;          // 客户端递增：有新的开关请求
    uint32_t reqCmd;          // 1 = 切换切枪动画，2 = 切换总开关
    uint32_t reqAck;          // 服务端已处理到哪个 reqSeq
    uint32_t reserved;

    // ---- 客户端测量回传（客户端写，服务端读）
    uint32_t testReportSeq;      // 每次「一次新的切枪」+1
    uint32_t testReportFlags;    // kTestReport* 位
    uint32_t testSwitchCount;    // 本次测量内的切枪次数
    uint32_t testFireCount;      // 本次测量内的开火发数（服务端 fireSeq 快照）
    float testLatencyMs;         // 最近一次「本地按下 → 服务端确认」时差
    float testDuration;          // 最近一次实际使用的曲线时长（秒）
    float testAmount;            // 最近一次实际使用的下沉幅度
    float testDeployRemaining;   // 确认时引擎给出的 deploy 剩余（秒）
    uint32_t testWeaponClass;    // 武器分类
    uint32_t testAnimHash;       // 动画类名哈希
    float testZ;                 // 当前合成后的 viewmodel_offset_z
    float testX;                 // 当前合成后的 viewmodel_offset_x
    float testBobLat;            // 当前左右晃动量（已缩放）
    float testBobVert;           // 当前上下晃动量（已缩放）
    float testLower;             // 当前跑动下沉量（已缩放）
    float testRecoil;            // 当前上扬量
    float testSpeed;             // 当前水平速度
    float testSumDuration;       // 已确认切枪的曲线时长累加
    float testSumLatency;        // 已确认切枪的延迟累加（毫秒）
    uint32_t testSamples;        // 已确认切枪样本数

    // ---- 服务端测量模式（服务端写，客户端读）
    uint32_t testSession;     // 每次 !feel test 开始 +1
    uint32_t testMode;        // 1 = 正在采集
    uint32_t testReserved;    // 保留
    uint32_t testStarted;     // 开始时的服务端毫秒时钟
    uint32_t reserved2[4];
};
#pragma pack(pop)

static_assert(sizeof(SharedState) == 192, "SharedState 必须与服务端 FeelLink.cs 的 192 字节布局一致");
static_assert(offsetof(SharedState, testReportSeq) == 80);
static_assert(offsetof(SharedState, testSamples) == 156);
static_assert(offsetof(SharedState, testSession) == 160);
static_assert(offsetof(SharedState, testStarted) == 172);

constexpr uint32_t kStateMagic = 0x4C454546u; // 'FEEL'
constexpr uint32_t kStateVersion = 4u;

constexpr uint32_t kFlagWindowHook = 1u << 0;
constexpr uint32_t kFlagKeyInput = 1u << 1;
constexpr uint32_t kFlagLink = 1u << 2;

constexpr uint32_t kReqToggleQieqiang = 1u;
constexpr uint32_t kReqToggleFeel = 2u;

// testReportFlags 位定义。
constexpr uint32_t kTestReportActive = 1u << 0;   // 测量进行中
constexpr uint32_t kTestReportSwitch = 1u << 1;   // 最近一条记录是切枪事件
constexpr uint32_t kTestReportLive = 1u << 2;     // z/x/bob 等实时值有效

// 客户端侧的测量值打包。字段与服务端 FeelTestReportBlock 一一对应。
struct TestReport
{
    uint32_t flags = 0;
    uint32_t switches = 0;
    uint32_t fires = 0;
    float latencyMs = -1.0f;
    float duration = 0.0f;
    float amount = 0.0f;
    float deployRemaining = 0.0f;
    uint32_t weaponClass = 0;
    uint32_t animHash = 0;
    float z = 0.0f;
    float x = 0.0f;
    float bobLat = 0.0f;
    float bobVert = 0.0f;
    float lower = 0.0f;
    float recoil = 0.0f;
    float speed = 0.0f;
    float sumDuration = 0.0f;
    float sumLatency = 0.0f;
    uint32_t samples = 0;
};

// 创建（或打开）共享内存并映射视图。可以重复调用。
bool StateOpen();
void StateClose();

// 只读视图，未挂载时返回 nullptr。不要长期缓存指针。
const SharedState* StateView();

// 服务端是否在线：magic/version 对得上，且心跳没超过 maxAgeMs。
bool StateServerLive(int maxAgeMs = 15000);

// 客户端心跳：每秒调一次，顺便把能力位报给服务端（服务端用它在聊天里显示「客户端已注入」）。
void StateHeartbeat(uint32_t flags);

// 请求服务端执行一次开关（F8 / 本地按键走到这里）。
// 服务端每 50ms 轮询一次共享内存，处理后在聊天里回显，所以不依赖会被人拦截的 bind 指令。
void StateRequestToggle(uint32_t cmd);

// ---- !feel test 测量模式 ----

// 服务端当前是否处于测量模式。true 时 session 为本次测量编号（变化 = 新一次测量）。
// 共享内存被旧版服务端（80 字节映射）创建时返回 false。
bool StateTestMode(uint32_t& session);

// 把客户端测量值写回服务端。newSwitch=true 时递增序号，服务端据此识别「新的一次切枪」。
// 只有 32 位对齐的普通存储，服务端按字段读取，不需要锁。
void StateTestPublish(const TestReport& report, bool newSwitch);
} // namespace feel
