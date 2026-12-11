using CounterStrikeSharp.API;
using CounterStrikeSharp.API.Core;

namespace CSGOFeel;

/// <summary>
/// <c>!feel test</c>：进游戏实测切枪 / 晃动 / 上扬的实时数值与时序。
///
/// 数据来源分两路，互不依赖：
///   · 服务端：换枪事件 + 引擎真实 deploy 剩余 / 射速 / 动画类名；
///   · 客户端：本地按下 → 服务端确认的延迟、实际使用的曲线时长与幅度、
///     当前合成的 offset 与 bob 分量（通过共享内存回传）。
///
/// 结束时按武器类别给出可直接粘回 csgo_feel.ini 的 switch_duration_* 建议值。
/// 不写弹道 / 射速 / 移动速度，也不改任何 gameplay 时序。
/// </summary>
public sealed partial class CSGOFeelPlugin
{
    private const float TestWindowSeconds = 30.0f;

    private bool _testActive;
    private uint _testSession;
    private float _testStarted;
    private uint _lastTestReportSeq;
    private uint _lastTestSwitchSeq;
    private uint _testFireStart;
    private readonly List<TestSwitchRecord> _testRecords = new();

    private readonly record struct TestSwitchRecord(
        uint ClassId, uint AnimHash, float DeployRemaining,
        float Duration, float Amount, float LatencyMs, bool FromClient);

    /// <summary>聊天 / 控制台的 <c>!feel test</c> 子命令。</summary>
    private bool HandleFeelTest(CCSPlayerController player, string rest)
    {
        switch (rest.Trim().ToLowerInvariant())
        {
            case "":
                if (_testActive) StopFeelTest(player, auto: false);
                else StartFeelTest(player);
                return true;

            case "on" or "start" or "begin" or "1":
                StartFeelTest(player);
                return true;

            case "off" or "stop" or "end" or "0":
                StopFeelTest(player, auto: false);
                return true;

            case "now" or "live" or "status":
                PrintFeelTestLive(player);
                return true;

            default:
                Reply(player, $"用法 {CC.Gold}!feel test{CC.White} 开始/结束 · {CC.Gold}!feel test now{CC.White} 看实时值");
                return true;
        }
    }

    private void StartFeelTest(CCSPlayerController player)
    {
        _testSession++;
        _testActive = true;
        _testStarted = Server.CurrentTime;
        _testRecords.Clear();
        _lastTestReportSeq = 0;
        _lastTestSwitchSeq = _switchSeq;
        _testFireStart = _fireSeq;

        bool linkOk = FeelLink.SetTestMode(_testSession, true);

        Reply(player, $"测量开始（{TestWindowSeconds:0} 秒或 {CC.Gold}!feel test{CC.White} 结束）：切一遍各类武器、开几枪。");
        if (!linkOk)
            Reply(player, $"{CC.Grey}共享内存为旧版 / 不可用，只能记录服务端侧数据（客户端未注入或版本不一致）。{CC.White}");
        FeelLog.Write($"!feel test 开始（session={_testSession}，玩家 {player.PlayerName}，client={linkOk}）");
    }

    private void StopFeelTest(CCSPlayerController player, bool auto)
    {
        if (!_testActive)
        {
            Reply(player, "没有进行中的测量。");
            return;
        }

        _testActive = false;
        FeelLink.SetTestMode(_testSession, false);
        FeelLog.Write($"!feel test 结束（session={_testSession}，记录 {_testRecords.Count} 次，auto={auto}）");
        PrintFeelTestSummary(player, auto);
    }

    /// <summary>每 tick 调用：补服务端记录、读客户端回传、处理超时。</summary>
    private void TickFeelTest(CCSPlayerController? owner, CCSPlayerPawn? pawn)
    {
        if (!_testActive) return;

        float now = Server.CurrentTime;
        if (now - _testStarted > TestWindowSeconds)
        {
            if (owner != null) StopFeelTest(owner, auto: true);
            else
            {
                _testActive = false;
                FeelLink.SetTestMode(_testSession, false);
            }
            return;
        }

        if (owner == null) return;

        // 服务端侧记录：即使客户端没注入，也能拿到引擎的 deploy 剩余 / 动画类名。
        if (_switchSeq != _lastTestSwitchSeq)
        {
            _lastTestSwitchSeq = _switchSeq;
            var weapon = FeelWeaponInfo.Read(pawn, _lastSwitchTime);
            if (weapon.ClassId != (uint)FeelWeaponClass.Unknown)
                _testRecords.Add(new TestSwitchRecord(weapon.ClassId, weapon.AnimHash,
                    weapon.DeployRemaining, 0.0f, 0.0f, -1.0f, false));
        }

        if (!FeelLink.TryReadTestReport(out FeelTestReportBlock report)) return;
        if (report.Seq == _lastTestReportSeq) return;
        _lastTestReportSeq = report.Seq;

        // 只处理切枪记录；会话开始和 100ms 一次的实时包不刷聊天。
        if ((report.Flags & FeelLink.FlagTestSwitch) == 0) return;

        // 同一次切枪：客户端记录比服务端记录多了延迟 / 实际曲线，合并掉，不重复计数。
        if (_testRecords.Count > 0 && !_testRecords[^1].FromClient)
        {
            TestSwitchRecord last = _testRecords[^1];
            _testRecords[^1] = last with
            {
                AnimHash = report.AnimHash != 0 ? report.AnimHash : last.AnimHash,
                DeployRemaining = report.DeployRemaining > 0.0f ? report.DeployRemaining : last.DeployRemaining,
                Duration = report.Duration,
                Amount = report.Amount,
                LatencyMs = report.LatencyMs,
                FromClient = true,
            };
        }
        else
        {
            _testRecords.Add(new TestSwitchRecord(report.WeaponClass, report.AnimHash,
                report.DeployRemaining, report.Duration, report.Amount, report.LatencyMs, true));
        }

        string latency = report.LatencyMs >= 0.0f ? $"{report.LatencyMs:0}ms" : "拾取/自动";
        string deploy = report.DeployRemaining > 0.0f ? $"{report.DeployRemaining:0.00}s" : "—";
        Reply(owner, $"[test] {WeaponClassName(report.WeaponClass)} · 引擎 deploy {deploy} · 本地→服务端 {latency} · 曲线 {report.Duration:0.00}s · 幅度 {report.Amount:0.00}");
    }

    private void PrintFeelTestLive(CCSPlayerController player)
    {
        if (FeelLink.TryReadTestReport(out FeelTestReportBlock r) && r.Seq != 0)
        {
            string latency = r.LatencyMs >= 0.0f ? $"{r.LatencyMs:0}ms" : "—";
            Reply(player, $"实时 z={r.Z:+0.00;-0.00;0.00} x={r.X:+0.00;-0.00;0.00} · 左右 {r.BobLat:+0.00;-0.00;0.00} 上下 {r.BobVert:+0.00;-0.00;0.00} · 下沉 {r.Lower:0.00} · 上扬 {r.Recoil:+0.00;-0.00;0.00} · 速度 {r.Speed:0}");
            Reply(player, $"本次 {r.SwitchCount} 次切枪 / {r.FireCount} 发 · 最近一次延迟 {latency} · 曲线 {r.Duration:0.00}s · 幅度 {r.Amount:0.00}");
        }
        else
        {
            Reply(player, $"{CC.Grey}还没有收到客户端测量数据（客户端未注入 / 版本不一致）。{CC.White}");
        }

        var weapon = FeelWeaponInfo.Read(player.PlayerPawn?.Value, _lastSwitchTime);
        Reply(player, $"服务端：{WeaponClassName(weapon.ClassId)} · deploy 剩余 {weapon.DeployRemaining:0.00}s · 射速 {weapon.CycleTime:0.000}s");
    }

    private void PrintFeelTestSummary(CCSPlayerController player, bool auto)
    {
        int switches = _testRecords.Count;
        uint fires = _fireSeq >= _testFireStart ? _fireSeq - _testFireStart : 0;
        var latencies = _testRecords.Where(r => r.LatencyMs >= 0.0f).Select(r => r.LatencyMs).ToList();

        Reply(player, $"测量{(auto ? "超时结束" : "结束")}：{switches} 次切枪 / {fires} 发"
            + (latencies.Count > 0 ? $" · 本地→服务端平均 {latencies.Average():0}ms" : string.Empty));

        if (switches == 0)
        {
            Reply(player, "没有记录到切枪。确认客户端 DLL 已注入、切枪动画已开启，再试一次。");
            return;
        }

        Reply(player, $"{CC.Gold}建议写回 csgo_feel.ini（按引擎 deploy 剩余取中位）：{CC.White}");
        foreach (var group in _testRecords.GroupBy(r => r.ClassId).OrderBy(g => g.Key))
        {
            string? key = ClassKey(group.Key);
            if (key == null) continue;

            var deploy = group.Where(r => r.DeployRemaining > 0.0f).Select(r => r.DeployRemaining).ToList();
            var amounts = group.Where(r => r.Amount > 0.0f).Select(r => r.Amount).ToList();

            string durationText = deploy.Count > 0
                ? $"switch_duration_{key}={Median(deploy):0.00}（{group.Count()} 次）"
                : $"switch_duration_{key}=—（缺 deploy 数据）";
            string amountText = amounts.Count > 0
                ? $" · 当前幅度 {Median(amounts):0.00}"
                : string.Empty;
            Reply(player, $"  {durationText}{amountText}");
        }

        Reply(player, $"{CC.Grey}幅度是本地合成值；想调就改 switch_amount_<类>。以上数值只影响视觉，不改射速/弹道。{CC.White}");
    }

    private static float Median(IEnumerable<float> source)
    {
        var values = source.ToList();
        if (values.Count == 0) return 0.0f;
        values.Sort();
        int mid = values.Count / 2;
        return values.Count % 2 == 1 ? values[mid] : (values[mid - 1] + values[mid]) * 0.5f;
    }

    private static string? ClassKey(uint classId) => ((FeelWeaponClass)classId) switch
    {
        FeelWeaponClass.Rifle => "rifle",
        FeelWeaponClass.Smg => "smg",
        FeelWeaponClass.Pistol => "pistol",
        FeelWeaponClass.Sniper => "sniper",
        FeelWeaponClass.Shotgun => "shotgun",
        FeelWeaponClass.Lmg => "lmg",
        FeelWeaponClass.Knife => "knife",
        FeelWeaponClass.Grenade => "grenade",
        FeelWeaponClass.C4 => "c4",
        _ => null
    };
}
