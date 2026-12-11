using System.Reflection;
using System.Runtime.InteropServices;
using CSGOFeel;

// 服务端插件的离线冒烟测试：不启动 CS2，只验证预设与下发指令文本。
// 用法: dotnet run --project tools\plugintest

string[] presets = ["csgo", "pro", "cs2", "video", "off"];

foreach (string key in presets)
{
    PlayerPrefs prefs = PlayerPrefs.FromPreset(key);
    Console.WriteLine($"===== {key} =====");
    foreach (string cmd in CSGOFeelPlugin.BuildCommands(prefs))
        Console.WriteLine("  " + cmd);
    Console.WriteLine();
}

// 边界值：关闭全部功能 + 极端参数，确认格式化不会崩、不会出现科学计数法
PlayerPrefs edge = new()
{
    Preset = "edge", Bob = false, Shangyang = false, ViewmodelRecoil = false,
    Lower = 0, Lat = 0, Vert = 0, Cycle = 0.1, ShiftLeft = 0, ShiftRight = 0,
    PunchDecay = 5, Scale = 3
};

Console.WriteLine("===== edge =====");
foreach (string cmd in CSGOFeelPlugin.BuildCommands(edge))
    Console.WriteLine("  " + cmd);

// 视频 BV1zZJZ67ELZ 控制台实际显示的一组值，必须能一字不差地重新下发。
PlayerPrefs video = PlayerPrefs.FromPreset("video");
if (video.Lower != 20 || video.Lat != 0.2 || video.Vert != 0.2 ||
    video.Cycle != 0.98 || video.Up != 0.5 || !video.BobParams)
    throw new Exception("video preset does not match BV1zZJZ67ELZ console values");

var videoCmds = CSGOFeelPlugin.BuildCommands(video).ToList();
foreach (string expected in new[] {
    "cl_bob 1", "cl_bob_lower_amt 20", "cl_bob_params 1",
    "cl_bobamt_lat 0.2", "cl_bobamt_vert 0.2", "cl_bobcycle 0.98", "cl_bobup 0.5" })
    if (!videoCmds.Contains(expected))
        throw new Exception($"missing push command: {expected}");

int count = CSGOFeelPlugin.BuildCommands(PlayerPrefs.FromPreset("csgo")).Count();

// ---------------------------------------------------------------------------
// 共享内存布局核对。
//
// 服务端与客户端靠两段命名共享内存通信，两端都是「按字节偏移」读写的，
// 没有类型系统兜底：结构体的字段偏移或大小一旦和服务端对不上，
// 表现是随机的（读出 NaN、开关乱跳），而不是编译错误。
//
// 这里逐个字段核对：
//   TelemetryFrame      ↔ client/src/telemetry.h 的 Telemetry（160 字节）
//   FeelLinkServerBlock ↔ client/src/state.h 的 SharedState 的服务端段（44 字节，写在偏移 4）
// 改任何一边都必须同步改这里，否则冒烟测试会拦下来。
// ---------------------------------------------------------------------------

// client/src/telemetry.h 里 Telemetry 的字段名 -> 期望偏移
var telemetryOffsets = new (string Field, int Offset)[]
{
    ("Magic", 0), ("Version", 4), ("Sequence", 8), ("Pid", 12),
    ("Tick", 16), ("SteamId", 24),
    ("Vx", 32), ("Vy", 36), ("Vz", 40), ("Yaw", 44),
    ("Flags", 48), ("Alive", 52), ("Enabled", 56), ("Bob", 60),
    ("Lower", 64), ("Lat", 68), ("Vert", 72), ("Cycle", 76),
    ("ShiftLeft", 80), ("ShiftRight", 84),
    ("QieqiangAmount", 88), ("QieqiangTime", 92), ("AnimFlags", 96),
    ("FireSeq", 100), ("SwitchSeq", 104), ("RecoilScale", 108), ("PunchDecay", 112),
    ("PunchPitch", 116), ("PunchYaw", 120), ("PunchFlags", 124),
    ("BobUp", 128), ("BobFlags", 132), ("Reserved3", 136), ("Reserved4", 140),
    ("WeaponClass", 144), ("WeaponFlags", 148), ("FireTick", 152), ("NextAttackDt", 156),
    ("DeployRemaining", 160), ("CycleTime", 164), ("AnimHash", 168), ("SwitchFlags", 172),
    ("Reserved5", 176), ("Reserved6", 180), ("Reserved7", 184), ("Reserved8", 188),
};

foreach (var (field, expected) in telemetryOffsets)
{
    int actual = Marshal.OffsetOf<TelemetryFrame>(field).ToInt32();
    if (actual != expected)
        throw new Exception($"TelemetryFrame.{field} offset {actual} != {expected}");
}

if (Marshal.SizeOf<TelemetryFrame>() != 192)
    throw new Exception($"TelemetryFrame size {Marshal.SizeOf<TelemetryFrame>()} != 192");

// 服务端段：相对偏移 + 4 = 全局偏移（写在共享内存的偏移 4）
var linkBlockOffsets = new (string Field, int GlobalOffset)[]
{
    ("Version", 4), ("Enabled", 8), ("Qieqiang", 12), ("Amount", 16), ("Time", 20),
    ("Bob", 24), ("SwitchSeq", 28), ("ServerTick", 32), ("ServerPid", 40), ("ServerBuild", 44),
};

Type linkBlockType = typeof(CSGOFeelPlugin).Assembly
    .GetType("CSGOFeel.FeelLinkServerBlock")
    ?? throw new Exception("FeelLinkServerBlock type not found");

foreach (var (field, expected) in linkBlockOffsets)
{
    FieldInfo fi = linkBlockType.GetField(field)
        ?? throw new Exception($"FeelLinkServerBlock.{field} not found");
    int actual = (int)fi.GetCustomAttribute<FieldOffsetAttribute>()!.Value + 4;
    if (actual != expected)
        throw new Exception($"FeelLinkServerBlock.{field} global offset {actual} != {expected}");
}

// 整块写不能越界盖到客户端独占段（偏移 48..80）。
// 结构体声明 44 字节但含 ulong（8 字节对齐），万一被补齐到 48，
// 从偏移 4 写就会盖掉 clientTick —— 这里直接钉死大小。
int linkBlockSize = Marshal.SizeOf(linkBlockType);
if (linkBlockSize != 44)
    throw new Exception($"FeelLinkServerBlock size {linkBlockSize} != 44 (would overrun client fields at 48)");
if (4 + linkBlockSize > 48)
    throw new Exception($"FeelLinkServerBlock writes past offset 48: 4+{linkBlockSize}");

// ---------------------------------------------------------------------------
// !feel test 回传块（全局偏移 80..159）必须与 client/src/state.h 一致。
// ---------------------------------------------------------------------------
Type reportType = typeof(CSGOFeelPlugin).Assembly
    .GetType("CSGOFeel.FeelTestReportBlock")
    ?? throw new Exception("FeelTestReportBlock type not found");

var reportOffsets = new (string Field, int Offset)[]
{
    ("Seq", 0), ("Flags", 4), ("SwitchCount", 8), ("FireCount", 12),
    ("LatencyMs", 16), ("Duration", 20), ("Amount", 24), ("DeployRemaining", 28),
    ("WeaponClass", 32), ("AnimHash", 36), ("Z", 40), ("X", 44),
    ("BobLat", 48), ("BobVert", 52), ("Lower", 56), ("Recoil", 60),
    ("Speed", 64), ("SumDuration", 68), ("SumLatency", 72), ("Samples", 76),
};

foreach (var (field, expected) in reportOffsets)
{
    FieldInfo fi = reportType.GetField(field)
        ?? throw new Exception($"FeelTestReportBlock.{field} not found");
    int actual = (int)fi.GetCustomAttribute<FieldOffsetAttribute>()!.Value;
    if (actual != expected)
        throw new Exception($"FeelTestReportBlock.{field} offset {actual} != {expected}");
}

int reportSize = Marshal.SizeOf(reportType);
if (reportSize != 80)
    throw new Exception($"FeelTestReportBlock size {reportSize} != 80 (global 80..159)");

Console.WriteLine();
Console.WriteLine($"OK: {presets.Length} presets + edge, {count} commands per push; " +
    $"telemetry 192B/{telemetryOffsets.Length} fields + link 44B/{linkBlockOffsets.Length} fields " +
    $"+ test report 80B/{reportOffsets.Length} fields verified.");
