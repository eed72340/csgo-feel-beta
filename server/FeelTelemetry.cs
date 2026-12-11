using System.IO.MemoryMappedFiles;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;
using CounterStrikeSharp.API.Core;

namespace CSGOFeel;

/// <summary>
/// 遥测快照的线上布局。
///
/// 这个结构体必须与 client/src/telemetry.h 的 Telemetry 逐字节一致：
/// 偏移、大小、字段顺序全部对得上，两端才能各读各的字段而不做任何转换。
/// tools\plugintest 会用 Marshal.OffsetOf 逐个字段核对，改这里必须同步改那边。
/// </summary>
[StructLayout(LayoutKind.Explicit, Size = 192)]
public struct TelemetryFrame
{
    [FieldOffset(0)] public uint Magic;
    [FieldOffset(4)] public uint Version;
    [FieldOffset(8)] public uint Sequence;
    [FieldOffset(12)] public uint Pid;
    [FieldOffset(16)] public ulong Tick;
    [FieldOffset(24)] public ulong SteamId;
    [FieldOffset(32)] public float Vx;
    [FieldOffset(36)] public float Vy;
    [FieldOffset(40)] public float Vz;
    [FieldOffset(44)] public float Yaw;
    [FieldOffset(48)] public uint Flags;
    [FieldOffset(52)] public int Alive;
    [FieldOffset(56)] public int Enabled;
    [FieldOffset(60)] public int Bob;
    [FieldOffset(64)] public float Lower;
    [FieldOffset(68)] public float Lat;
    [FieldOffset(72)] public float Vert;
    [FieldOffset(76)] public float Cycle;
    [FieldOffset(80)] public float ShiftLeft;
    [FieldOffset(84)] public float ShiftRight;
    [FieldOffset(88)] public float QieqiangAmount;
    [FieldOffset(92)] public float QieqiangTime;
    [FieldOffset(96)] public uint AnimFlags;
    [FieldOffset(100)] public uint FireSeq;
    [FieldOffset(104)] public uint SwitchSeq;
    [FieldOffset(108)] public float RecoilScale;
    [FieldOffset(112)] public float PunchDecay;
    [FieldOffset(116)] public float PunchPitch;
    [FieldOffset(120)] public float PunchYaw;
    [FieldOffset(124)] public uint PunchFlags;
    [FieldOffset(128)] public float BobUp;
    [FieldOffset(132)] public uint BobFlags;
    [FieldOffset(136)] public uint Reserved3;
    [FieldOffset(140)] public uint Reserved4;
    [FieldOffset(144)] public uint WeaponClass;
    [FieldOffset(148)] public uint WeaponFlags;
    [FieldOffset(152)] public uint FireTick;
    [FieldOffset(156)] public float NextAttackDt;
    [FieldOffset(160)] public float DeployRemaining;
    [FieldOffset(164)] public float CycleTime;
    [FieldOffset(168)] public uint AnimHash;
    [FieldOffset(172)] public uint SwitchFlags;
    [FieldOffset(176)] public uint Reserved5;
    [FieldOffset(180)] public uint Reserved6;
    [FieldOffset(184)] public uint Reserved7;
    [FieldOffset(188)] public uint Reserved8;
}

// Separate from the old 80-byte control protocol. Single server-thread writer;
// sequence is odd during publication. Never identify a player by connection order.
//
// Layout is fixed at 192 bytes and shared with client/src/telemetry.h:
//   0 magic / 4 version / 8 sequence / 12 pid
//   16 tick / 24 steamId
//   32 vx / 36 vy / 40 vz / 44 yaw
//   48 flags / 52 alive / 56 enabled / 60 bob
//   64 lower / 68 lat / 72 vert / 76 cycle / 80 shiftLeft / 84 shiftRight
//   88 qieqiangAmount / 92 qieqiangTime / 96 animFlags
//   100 fireSeq / 104 switchSeq / 108 recoilScale / 112 punchDecay
//   116 punchPitch / 120 punchYaw / 124 punchFlags
//   128 bobUp / 132 bobFlags / 136 reserved / 140 reserved
//   144 weaponClass / 148 weaponFlags / 152 fireTick / 156 nextAttackDt
//   160 deployRemaining / 164 cycleTime / 168 animHash / 172 switchFlags
//   176..191 reserved
//
// v2 adds the animation block (88..116). v3 adds cl_bobup / cl_bob_params /
// cl_usenewbob at 128..135. v4 adds weapon class / flags / last fire tick /
// primary-attack cooldown at 144..159. v5 adds deploy / cycle / anim class /
// reload flags at 160..175. Old clients stop at an earlier length and fall
// back to the ini, so an old client against a new server stays safe.
[System.Runtime.Versioning.SupportedOSPlatform("windows")]
internal sealed class FeelTelemetry : IDisposable
{
    private const uint Version = 5;
    private const int LayoutBytes = 192;
    private const uint Magic = 0x544C4546u;

    private const int SeqOffset = 8;
    private const int SeqSize = 4;
    private const int HeadBytes = 8;                       // [0,8) 不含 sequence
    private const int TailOffset = SeqOffset + SeqSize;    // 12
    private const int TailBytes = LayoutBytes - TailOffset; // 180

    private MemoryMappedFile? _file;
    private MemoryMappedViewAccessor? _view;
    // 直接指向映射区，省掉每次写都要重新拿指针的开销。
    // 用 IntPtr 存是因为 C# 的类成员不允许裸指针类型。
    private IntPtr _base;
    private bool _pointerHeld;
    // 命名共享内存是 Windows 概念（Local\ 对象名）；Linux/macOS 上 CreateOrOpen 会直接抛
    // PlatformNotSupportedException。每 tick 抛一次异常代价很高，所以失败一次就永久关掉。
    private bool _disabled;
    private int _sequence;

    /// <summary>
    /// 打开通道并长期持有一个裸指针。
    ///
    /// 原来每 tick 要做 30 多次 <c>MemoryMappedViewAccessor.Write</c>，
    /// 每次调用内部都会取一次安全句柄的指针（一次 Interlocked 引用计数）
    /// 再释放，64Hz 下就是每秒近两千次无谓的原子操作。
    /// 直接拿住映射区的指针，写入就退化成普通的内存拷贝。
    /// </summary>
    private bool EnsureOpen()
    {
        if (_pointerHeld) return true;
        if (_disabled) return false;
        if (!OperatingSystem.IsWindows())
        {
            _disabled = true;
            LastError = "命名共享内存仅 Windows 支持：已在此平台停用遥测通道";
            return false;
        }

        try
        {
            _file ??= MemoryMappedFile.CreateOrOpen(@"Local\csgo_feel_telemetry_v1", LayoutBytes);
            _view ??= _file.CreateViewAccessor(0, LayoutBytes, MemoryMappedFileAccess.ReadWrite);
            unsafe
            {
                byte* ptr = null;
                _view.SafeMemoryMappedViewHandle.AcquirePointer(ref ptr);
                _base = (IntPtr)ptr;
            }
            _pointerHeld = true;
            return true;
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
            return false;
        }
    }

    public string? LastError { get; private set; }

    public void Publish(CCSPlayerController player, CCSPlayerPawn? pawn, PlayerPrefs prefs, uint fireSeq, uint switchSeq,
                        bool punchOk, float punchPitch, float punchYaw,
                        WeaponTelemetry weapon, uint fireTick)
    {
        if (!EnsureOpen()) return;
        if (pawn == null || !pawn.IsValid) { Invalidate(); return; }

        // 一次拼好 192 字节。
        TelemetryFrame frame = new()
        {
            Magic = Magic,
            Version = Version,
            Pid = (uint)Environment.ProcessId,
            Tick = (ulong)Environment.TickCount64,
            SteamId = player.SteamID,
            Vx = pawn.AbsVelocity.X,
            Vy = pawn.AbsVelocity.Y,
            Vz = pawn.AbsVelocity.Z,
            Yaw = pawn.EyeAngles.Y,
            Flags = pawn.Flags,
            Alive = player.PawnIsAlive ? 1 : 0,
            Enabled = prefs.Enabled ? 1 : 0,
            Bob = prefs.Bob ? 1 : 0,
            Lower = (float)prefs.Lower,
            Lat = (float)prefs.Lat,
            Vert = (float)prefs.Vert,
            Cycle = (float)prefs.Cycle,
            ShiftLeft = (float)prefs.ShiftLeft,
            ShiftRight = (float)prefs.ShiftRight,

            // ---- v2：动画参数
            QieqiangAmount = (float)Math.Clamp(prefs.QieqiangAmount, 0.0, 2.5),
            QieqiangTime = (float)Math.Clamp(prefs.QieqiangTime, 0.10, 2.0),
            AnimFlags = AnimFlags(prefs),

            // 上扬只认「真实开火事件」的计数，幅度在客户端按 viewmodel_recoil_scale 缩放。
            // 不在服务端按武器表编后坐角度——那需要每把枪的实测数据，本仓库没有。
            FireSeq = fireSeq,
            SwitchSeq = switchSeq,
            RecoilScale = (float)Math.Clamp(prefs.Scale, 0.0, 3.0),
            PunchDecay = (float)Math.Clamp(prefs.PunchDecay, 5, 60),

            // 真实后坐角由调用方读好传进来（每 tick 只读一次 schema）。
            // 拿不到就置 0 并清有效位，客户端退回「开火计数」那条近似路径。
            PunchPitch = punchOk ? punchPitch : 0.0f,
            PunchYaw = punchOk ? punchYaw : 0.0f,
            PunchFlags = punchOk ? PunchFlags.Live : 0u,

            // ---- v3：cl_bob 全指令收尾
            BobUp = (float)Math.Clamp(prefs.Up, 0.0, 1.0),
            BobFlags = BobFlags(prefs),
            Reserved3 = 0,
            Reserved4 = 0,

            // ---- v4：武器上下文。客户端只用它做「该不该预测 / 该不该撤销」的门控，
            // 不据此改射速或弹道；空仓位在换枪瞬间可能读不到，交给回执窗口兜底。
            WeaponClass = weapon.ClassId,
            WeaponFlags = weapon.Flags,
            FireTick = fireTick,
            NextAttackDt = weapon.NextAttackDt,

            // ---- v5：切换状态机上下文
            DeployRemaining = weapon.DeployRemaining,
            CycleTime = weapon.CycleTime,
            AnimHash = weapon.AnimHash,
            SwitchFlags = weapon.SwitchFlags,
            Reserved5 = 0,
            Reserved6 = 0,
            Reserved7 = 0,
            Reserved8 = 0,
        };

        // seqlock：sequence 奇数 = 正在写，偶数 = 写完了。
        // 客户端读到奇数就跳过这一帧，读到偶数才认。
        //
        // 关键：sequence 那 4 个字节必须**只**由下面两次显式写入负责。
        // payload 用两次拷贝绕开 [8,12)，绝不能整块 memcpy 覆盖掉它——
        // memcpy 内部的写入顺序没有保证，万一 offset 8 最后才写，
        // 客户端就会看到「旧 sequence + 新 payload」的撕裂快照。
        uint oddSeq = (uint)++_sequence;
        uint evenSeq = (uint)++_sequence;

        unsafe
        {
            // IntPtr -> 裸指针只能在 unsafe 上下文里转，所以这里取一个局部指针用到底。
            // 注意别把局部变量叫 base——base 是 C# 的保留关键字。
            byte* dst = (byte*)_base;
            byte* src = (byte*)&frame;

            // Volatile.Write 保证这一次 4 字节写不会被重排到 payload 拷贝之后。
            // 序列号在偏移 8，必然 4 字节对齐，直接按 uint 重解释是安全的。
            Volatile.Write(ref *(uint*)(dst + SeqOffset), oddSeq);
            Thread.MemoryBarrier();

            Unsafe.CopyBlockUnaligned(dst, src, HeadBytes);
            Unsafe.CopyBlockUnaligned(dst + TailOffset, src + TailOffset, TailBytes);
            Thread.MemoryBarrier();

            Volatile.Write(ref *(uint*)(dst + SeqOffset), evenSeq);
        }
    }

    /// <summary>bit0 = cl_bob_params 自定义参数；bit1 = cl_usenewbob。与 telemetry.h 的 kBob* 对应。</summary>
    private static uint BobFlags(PlayerPrefs p)
    {
        uint flags = 0;
        if (p.BobParams) flags |= 1u << 0;
        if (p.NewBob) flags |= 1u << 1;
        return flags;
    }

    /// <summary>bit0 切枪动画 / bit1 枪口上扬 / bit2 枪模上扬。与 telemetry.h 的 kAnim* 对应。</summary>
    private static uint AnimFlags(PlayerPrefs p)
    {
        uint flags = 0;
        if (p.Qieqiang) flags |= 1u << 0;
        if (p.Shangyang) flags |= 1u << 1;
        if (p.ViewmodelRecoil) flags |= 1u << 2;
        return flags;
    }

    /// <summary>把 magic 清零：客户端读到 magic==0 就当这帧无效。</summary>
    public void Invalidate()
    {
        if (!_pointerHeld) return;
        unsafe
        {
            byte* dst = (byte*)_base;
            Volatile.Write(ref *(uint*)dst, 0u);
        }
    }

    public void Dispose()
    {
        Invalidate();
        if (_pointerHeld)
        {
            _view?.SafeMemoryMappedViewHandle.ReleasePointer();
            _pointerHeld = false;
        }
        _view?.Dispose();
        _file?.Dispose();
        _view = null;
        _file = null;
        _base = IntPtr.Zero;
    }
}

/// <summary>punchFlags 位定义，与 telemetry.h 的 kPunchLive 对应。</summary>
internal static class PunchFlags
{
    public const uint Live = 1u << 0;
}
