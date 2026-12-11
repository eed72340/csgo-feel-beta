using System.IO.MemoryMappedFiles;
using System.Runtime.CompilerServices;
using System.Runtime.InteropServices;

namespace CSGOFeel;

/// <summary>
/// 服务端插件到客户端 DLL（CSGOFeelClient.dll）的唯一通道。
///
/// 为什么不是 ConVar 或 ExecuteClientCommand：
///   <list type="bullet">
///   <item>客户端 DLL 是注入进去的，没有注册 ConVar 的能力，服务端改不了它的开关；</item>
///   <item>很多服务器（包括 Valve 官方服的策略）会拦截服务端下发的客户端指令，
///         走 ExecuteClientCommand 在部分环境里根本不生效。</item>
///   </list>
/// 共享内存对两边都是本机进程内的一次普通内存读写，没有中间层可拦截。
///
/// 布局必须和 client/src/state.h 的 SharedState 逐字节一致（共 192 字节），
/// 每个字段只有一个写者（服务端字段由服务端写、客户端字段由客户端写），所以不需要加锁。
/// </summary>

/// <summary>
/// 客户端 !feel test 回传块（全局偏移 80..159）。
/// 客户端是唯一写者；服务端按字段读取，32 位对齐访问在 x86 上不会读到半个值。
/// </summary>
[StructLayout(LayoutKind.Explicit, Size = 80)]
internal struct FeelTestReportBlock
{
    [FieldOffset(0)] public uint Seq;
    [FieldOffset(4)] public uint Flags;
    [FieldOffset(8)] public uint SwitchCount;
    [FieldOffset(12)] public uint FireCount;
    [FieldOffset(16)] public float LatencyMs;
    [FieldOffset(20)] public float Duration;
    [FieldOffset(24)] public float Amount;
    [FieldOffset(28)] public float DeployRemaining;
    [FieldOffset(32)] public uint WeaponClass;
    [FieldOffset(36)] public uint AnimHash;
    [FieldOffset(40)] public float Z;
    [FieldOffset(44)] public float X;
    [FieldOffset(48)] public float BobLat;
    [FieldOffset(52)] public float BobVert;
    [FieldOffset(56)] public float Lower;
    [FieldOffset(60)] public float Recoil;
    [FieldOffset(64)] public float Speed;
    [FieldOffset(68)] public float SumDuration;
    [FieldOffset(72)] public float SumLatency;
    [FieldOffset(76)] public uint Samples;
}

/// <summary>
/// 服务端独占的那一段（全局偏移 4..48，不含 magic）。
///
/// 刻意**不含** magic：客户端把 magic==0 当成「服务端不在线」，
/// 一旦 Publish 期间把 magic 清零再点亮，中间那个极短的窗口里
/// 正好被客户端轮询命中，客户端就会误判离线并退回 ini 配置。
/// 所以 magic 保持原值不动，由服务端在整块写完之后单独点亮。
///
/// 结构体相对偏移 = 全局偏移 - 4，用 Write(OffVersion, ref block) 一次写出去。
/// </summary>
[StructLayout(LayoutKind.Explicit, Size = 44)]
internal struct FeelLinkServerBlock
{
    [FieldOffset(0)] public uint Version;
    [FieldOffset(4)] public int Enabled;
    [FieldOffset(8)] public int Qieqiang;
    [FieldOffset(12)] public float Amount;
    [FieldOffset(16)] public float Time;
    [FieldOffset(20)] public int Bob;
    [FieldOffset(24)] public int SwitchSeq;
    [FieldOffset(28)] public ulong ServerTick;
    [FieldOffset(36)] public uint ServerPid;
    [FieldOffset(40)] public uint ServerBuild;
}

[System.Runtime.Versioning.SupportedOSPlatform("windows")]
internal static class FeelLink
{
    private const string MapName = @"Local\csgo_feel_v2";
    private const int MapSize = 192;
    private const int LegacySize = 80;

    private const uint Magic = 0x4C454546; // 'FEEL'
    private const uint Version = 4;
    private const uint Build = 103;

    private const int OffMagic = 0;
    private const int OffVersion = 4;
    private const int OffEnabled = 8;
    private const int OffQieqiang = 12;
    private const int OffAmount = 16;
    private const int OffTime = 20;
    private const int OffBob = 24;
    private const int OffSwitchSeq = 28;
    private const int OffServerTick = 32;
    private const int OffServerPid = 40;
    private const int OffServerBuild = 44;
    private const int OffClientTick = 48;
    private const int OffClientPid = 56;
    private const int OffClientFlags = 60;
    private const int OffReqSeq = 64;
    private const int OffReqCmd = 68;
    private const int OffReqAck = 72;

    // 客户端测量回传（80..159）
    private const int OffTestReportSeq = 80;
    private const int OffTestReportFlags = 84;
    private const int OffTestSwitchCount = 88;
    private const int OffTestFireCount = 92;
    private const int OffTestLatencyMs = 96;
    private const int OffTestDuration = 100;
    private const int OffTestAmount = 104;
    private const int OffTestDeployRemaining = 108;
    private const int OffTestWeaponClass = 112;
    private const int OffTestAnimHash = 116;
    private const int OffTestZ = 120;
    private const int OffTestX = 124;
    private const int OffTestBobLat = 128;
    private const int OffTestBobVert = 132;
    private const int OffTestLower = 136;
    private const int OffTestRecoil = 140;
    private const int OffTestSpeed = 144;
    private const int OffTestSumDuration = 148;
    private const int OffTestSumLatency = 152;
    private const int OffTestSamples = 156;

    // 服务端测量模式（160..175）
    private const int OffTestSession = 160;
    private const int OffTestMode = 164;
    private const int OffTestStarted = 172;

    /// <summary>testReportFlags 位，与 state.h 的 kTestReport* 对应。</summary>
    public const uint FlagTestActive = 1u << 0;
    public const uint FlagTestSwitch = 1u << 1;
    public const uint FlagTestLive = 1u << 2;

    /// <summary>客户端上报的能力位，和 state.h 里的 kFlag* 对应。</summary>
    public const uint FlagWindowHook = 1u << 0;
    public const uint FlagKeyInput = 1u << 1;
    public const uint FlagLink = 1u << 2;

    /// <summary>客户端请求的命令，和 state.h 里的 kReq* 对应。</summary>
    public const uint ReqToggleQieqiang = 1u;
    public const uint ReqToggleFeel = 2u;

    private static MemoryMappedFile? _file;
    private static MemoryMappedViewAccessor? _view;
    private static int _size;
    // 命名共享内存只有 Windows 支持；非 Windows 上失败一次就永久关掉，避免每帧抛异常。
    private static bool _disabled;
    private static readonly object Gate = new();

    public static string? LastError { get; private set; }

    private static bool EnsureOpen()
    {
        if (_view != null) return true;
        if (_disabled) return false;
        if (!OperatingSystem.IsWindows())
        {
            _disabled = true;
            LastError = "命名共享内存仅 Windows 支持：已在此平台停用 Local\\csgo_feel_link";
            return false;
        }

        lock (Gate)
        {
            if (_view != null) return true;
            try
            {
                // CreateOrOpen：谁先起谁创建，另一个直接打开同一个对象
                _file = MemoryMappedFile.CreateOrOpen(MapName, MapSize, MemoryMappedFileAccess.ReadWrite);

                // 旧版进程可能已经建了 80 字节的映射；命名对象不能被放大，
                // 这时退回旧尺寸，测量回传不可用，但原有开关 / 心跳照旧工作。
                try
                {
                    _view = _file.CreateViewAccessor(0, MapSize, MemoryMappedFileAccess.ReadWrite);
                    _size = MapSize;
                }
                catch (Exception)
                {
                    _view = _file.CreateViewAccessor(0, LegacySize, MemoryMappedFileAccess.ReadWrite);
                    _size = LegacySize;
                    LastError = "共享内存为旧版 80 字节，!feel test 回传不可用";
                }

                // 注意：这里刻意不写 magic / 心跳。
                // 只有真正 Publish 过玩家偏好之后，客户端才认为「服务端在线」，
                // 否则刚加载插件的那一瞬间会用全 0 的页面把玩家的切枪动画关掉。
                _view.Write(OffVersion, Version);
                _view.Write(OffServerPid, (uint)Environment.ProcessId);
                _view.Write(OffServerBuild, Build);
                return true;
            }
            catch (Exception ex)
            {
                LastError = ex.Message;
                _view?.Dispose();
                _file?.Dispose();
                _view = null;
                _file = null;
                _size = 0;
                return false;
            }
        }
    }

    /// <summary>只建立通道，不发布任何偏好（插件加载时调用）。</summary>
    public static bool Open() => EnsureOpen();

    /// <summary>
    /// 把当前玩家的偏好写进共享内存，客户端 200ms 内生效。
    ///
    /// 原来是 7 次分字段写。这里改成：把服务端独占的那 44 字节（全局偏移 4..48，
    /// 不含 magic）整块写出去，最后单独把 magic 点亮——客户端靠 magic 判断服务端
    /// 在线，顺序不能变。一次整块写比 7 次带边界检查的 accessor 写便宜得多。
    ///
    /// magic 从不清零：清零再点亮会让中间那个窗口里的客户端误判「服务端离线」
    /// 并退回 ini 配置。整块写里本来就不含 magic，magic 保持原值，最后再写一次
    /// 同样的值，等价于「确保它已点亮」。
    /// </summary>
    public static void Publish(bool enabled, bool qieqiang, float amount, float time, bool bob = true)
    {
        if (!EnsureOpen()) return;

        try
        {
            var v = _view!;
            var block = new FeelLinkServerBlock
            {
                Version = Version,
                Enabled = enabled ? 1 : 0,
                Qieqiang = qieqiang ? 1 : 0,
                Amount = amount,
                Time = time,
                Bob = bob ? 1 : 0,
                SwitchSeq = 0,  // BumpSwitch 单独维护，这里不能覆盖
                ServerTick = (ulong)Environment.TickCount64,
                ServerPid = (uint)Environment.ProcessId,
                ServerBuild = Build,
            };

            // switchSeq 由 BumpSwitch 递增，先读回来再整块写回去。
            block.SwitchSeq = v.ReadInt32(OffSwitchSeq);

            v.Write(OffVersion, ref block);

            // magic 最后点亮：客户端看到 magic==0 时不会把这帧当有效数据。
            // 第一次 Publish 之前 magic 本来就是 0（EnsureOpen 刻意不写），
            // 这一句负责把它点亮；之后每次都写同样的值，不会产生「离线窗口」。
            v.Write(OffMagic, Magic);
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
        }
    }

    /// <summary>报告一次真实的换枪，客户端据此播一次切枪动画（滚轮 / 数字键 / 拾取都算）。</summary>
    public static void BumpSwitch()
    {
        if (!EnsureOpen()) return;

        try
        {
            var v = _view!;
            // 还没发布过偏好就不要动 seq：客户端此时也不认为服务端在线
            if (v.ReadUInt32(OffMagic) != Magic) return;

            int seq = v.ReadInt32(OffSwitchSeq);
            v.Write(OffSwitchSeq, seq + 1);
            v.Write(OffServerTick, (ulong)Environment.TickCount64);
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
        }
    }

    /// <summary>读取客户端心跳。返回 true 表示客户端 DLL 正在运行，且 5 秒内上报过。</summary>
    public static bool TryReadClient(out int ageMs, out uint flags)
    {
        ageMs = -1;
        flags = 0;

        if (!EnsureOpen()) return false;

        try
        {
            var v = _view!;
            ulong tick = v.ReadUInt64(OffClientTick);
            if (tick == 0) return false;

            flags = v.ReadUInt32(OffClientFlags);
            ulong now = (ulong)Environment.TickCount64;
            ageMs = tick > now ? 0 : (int)(now - tick);
            return ageMs <= 5000;
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
            return false;
        }
    }

    /// <summary>
    /// 客户端按 F8 / !qieqiang 时，把请求写在共享内存里，服务端轮询到这里执行。
    /// 这样即使服务器拦截了 bind 指令，按键照样能触发开关并回显。
    /// </summary>
    public static bool TryReadRequest(out int seq, out uint cmd)
    {
        seq = 0;
        cmd = 0;

        if (!EnsureOpen()) return false;

        try
        {
            var v = _view!;
            if (v.ReadUInt32(OffMagic) != Magic) return false;

            seq = (int)v.ReadUInt32(OffReqSeq);
            cmd = v.ReadUInt32(OffReqCmd);
            return seq != 0;
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
            return false;
        }
    }

    public static void AckRequest(int seq)
    {
        if (_view == null) return;

        try
        {
            _view.Write(OffReqAck, (uint)seq);
        }
        catch (Exception)
        {
            // 回执失败无所谓，客户端只是拿它写日志
        }
    }

    /// <summary>
    /// 读取客户端 !feel test 回传块。
    /// 返回 false 表示共享内存还是旧版 80 字节、或客户端从未上报过。
    /// </summary>
    public static bool TryReadTestReport(out FeelTestReportBlock report)
    {
        report = default;
        if (!EnsureOpen() || _size < MapSize) return false;

        try
        {
            var v = _view!;
            var value = new FeelTestReportBlock
            {
                Seq = v.ReadUInt32(OffTestReportSeq),
                Flags = v.ReadUInt32(OffTestReportFlags),
                SwitchCount = v.ReadUInt32(OffTestSwitchCount),
                FireCount = v.ReadUInt32(OffTestFireCount),
                LatencyMs = v.ReadSingle(OffTestLatencyMs),
                Duration = v.ReadSingle(OffTestDuration),
                Amount = v.ReadSingle(OffTestAmount),
                DeployRemaining = v.ReadSingle(OffTestDeployRemaining),
                WeaponClass = v.ReadUInt32(OffTestWeaponClass),
                AnimHash = v.ReadUInt32(OffTestAnimHash),
                Z = v.ReadSingle(OffTestZ),
                X = v.ReadSingle(OffTestX),
                BobLat = v.ReadSingle(OffTestBobLat),
                BobVert = v.ReadSingle(OffTestBobVert),
                Lower = v.ReadSingle(OffTestLower),
                Recoil = v.ReadSingle(OffTestRecoil),
                Speed = v.ReadSingle(OffTestSpeed),
                SumDuration = v.ReadSingle(OffTestSumDuration),
                SumLatency = v.ReadSingle(OffTestSumLatency),
                Samples = v.ReadUInt32(OffTestSamples),
            };
            report = value;
            return value.Seq != 0;
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
            return false;
        }
    }

    /// <summary>开启 / 结束测量会话。客户端每 2ms 读一次这两个字段。</summary>
    public static bool SetTestMode(uint session, bool active)
    {
        if (!EnsureOpen() || _size < MapSize) return false;

        try
        {
            var v = _view!;
            v.Write(OffTestSession, session);
            v.Write(OffTestStarted, (uint)Environment.TickCount);
            v.Write(OffTestMode, active ? 1u : 0u);
            return true;
        }
        catch (Exception ex)
        {
            LastError = ex.Message;
            return false;
        }
    }

    /// <summary>卸载时把 magic 清零：客户端会立刻判定「服务端不在线」，退回 ini 配置。</summary>
    public static void Close()
    {
        lock (Gate)
        {
            try
            {
                if (_view != null)
                {
                    _view.Write(OffServerTick, 0UL);
                    _view.Write(OffMagic, 0u);
                }
            }
            catch (Exception)
            {
                // 关闭阶段的异常没有意义，忽略
            }

            _view?.Dispose();
            _file?.Dispose();
            _view = null;
            _file = null;
            _size = 0;
        }
    }
}
