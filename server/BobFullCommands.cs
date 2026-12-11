using CounterStrikeSharp.API.Core;
using CounterStrikeSharp.API.Modules.Commands;
using System.Globalization;

namespace CSGOFeel;

/// <summary>
/// 附加模块：cl_bob 全指令族。
/// 复用主插件的 PlayerPrefs / 共享内存 telemetry / 客户端指令下发链路，
/// 不新增独立插件，也不依赖服务端模拟晃动。
/// </summary>
public sealed partial class CSGOFeelPlugin
{
    private enum BobParam
    {
        Lower,
        Lat,
        Vert,
        Cycle,
        Up,
        Params,
        ShiftLeft,
        ShiftRight
    }

    private void RegisterBobFullCommands()
    {
        AddCommand("css_bob", "cl_bob 全指令: css_bob [list|0|1|toggle|lower|lat|vert|cycle|up|params|shift] ...", OnBobFullCommand);
        AddCommand("css_bob_lower_amt", "cl_bob_lower_amt 查询/设置（建议 5~35）", OnBobLowerAmtCommand);
        AddCommand("css_bobamt_lat", "cl_bobamt_lat 查询/设置（0~2，建议 0.1~2）", OnBobLatCommand);
        AddCommand("css_bobamt_vert", "cl_bobamt_vert 查询/设置（0~2，建议 0.1~2）", OnBobVertCommand);
        AddCommand("css_bobcycle", "cl_bobcycle 查询/设置（0.12~2.0）", OnBobCycleCommand);
        AddCommand("css_bobup", "cl_bobup 查询/设置（0~1，0.5 为对称）", OnBobUpCommand);
        AddCommand("css_bob_params", "cl_bob_params 查询/设置：1=自定义参数，0=CS:GO legacy 参数", OnBobParamsCommand);
        AddCommand("css_viewmodel_shift_left_amt", "cl_viewmodel_shift_left_amt 查询/设置", OnShiftLeftCommand);
        AddCommand("css_viewmodel_shift_right_amt", "cl_viewmodel_shift_right_amt 查询/设置", OnShiftRightCommand);
    }

    // ------------------------------------------------------------ 控制台命令

    private void OnBobFullCommand(CCSPlayerController? player, CommandInfo info)
    {
        if (player == null || !player.IsValid) return;
        var p = GetPrefs(player);

        if (info.ArgCount <= 1)
        {
            PrintBobListing(player, p);
            return;
        }

        string sub = info.GetArg(1).ToLowerInvariant();
        switch (sub)
        {
            case "list" or "all" or "?":
                PrintBobListing(player, p);
                return;
            case "0" or "off" or "false":
                SetBobEnabled(player, p, false);
                return;
            case "1" or "on" or "true":
                SetBobEnabled(player, p, true);
                return;
            case "toggle":
                SetBobEnabled(player, p, !p.Bob);
                return;
            case "lower" or "lower_amt" or "bob_lower_amt":
                SetBobParamFromString(player, p, BobParam.Lower, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            case "lat" or "amt_lat" or "bobamt_lat":
                SetBobParamFromString(player, p, BobParam.Lat, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            case "vert" or "amt_vert" or "bobamt_vert":
                SetBobParamFromString(player, p, BobParam.Vert, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            case "cycle" or "bobcycle":
                SetBobParamFromString(player, p, BobParam.Cycle, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            case "up" or "bobup":
                SetBobParamFromString(player, p, BobParam.Up, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            case "params" or "bob_params":
                SetBobParamFromString(player, p, BobParam.Params, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            case "shift" or "shift_left":
                if (info.ArgCount >= 3)
                    SetBobParamFromString(player, p, BobParam.ShiftLeft, info.GetArg(2));
                else
                    PrintBobParam(player, p, BobParam.ShiftLeft);
                return;
            case "shift_right":
                SetBobParamFromString(player, p, BobParam.ShiftRight, info.ArgCount >= 3 ? info.GetArg(2) : null);
                return;
            default:
                Reply(player, $"未知子项 {CC.Gold}{sub}{CC.White}。用法: {CC.Gold}!bob list{CC.White} / {CC.Gold}!bob 0|1{CC.White} / {CC.Gold}!bob lower 20");
                return;
        }
    }

    private void OnBobLowerAmtCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.Lower);

    private void OnBobLatCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.Lat);

    private void OnBobVertCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.Vert);

    private void OnBobCycleCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.Cycle);

    private void OnBobUpCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.Up);

    private void OnBobParamsCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.Params);

    private void OnShiftLeftCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.ShiftLeft);

    private void OnShiftRightCommand(CCSPlayerController? player, CommandInfo info) =>
        HandleBobAlias(player, info, BobParam.ShiftRight);

    private void HandleBobAlias(CCSPlayerController? player, CommandInfo info, BobParam param)
    {
        if (player == null || !player.IsValid) return;
        var p = GetPrefs(player);

        if (info.ArgCount <= 1)
        {
            PrintBobParam(player, p, param);
            return;
        }

        SetBobParamFromString(player, p, param, info.GetArg(1));
    }

    // ------------------------------------------------------------ 聊天命令

    /// <summary>聊天 <c>!bob</c>：不带参数回显全指令，带参数等价于控制台。</summary>
    private void HandleBobChat(CCSPlayerController player, string arg)
    {
        var p = GetPrefs(player);
        if (arg.Length == 0)
        {
            PrintBobListing(player, p);
            return;
        }

        string[] parts = arg.Split(' ', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        string sub = parts[0].ToLowerInvariant();
        string? value = parts.Length >= 2 ? parts[1] : null;

        switch (sub)
        {
            case "list" or "all" or "?":
                PrintBobListing(player, p);
                return;
            case "0" or "off" or "false":
                SetBobEnabled(player, p, false);
                return;
            case "1" or "on" or "true":
                SetBobEnabled(player, p, true);
                return;
            case "toggle":
                SetBobEnabled(player, p, !p.Bob);
                return;
            case "lower" or "lower_amt":
                SetBobParamFromString(player, p, BobParam.Lower, value);
                return;
            case "lat" or "amt_lat":
                SetBobParamFromString(player, p, BobParam.Lat, value);
                return;
            case "vert" or "amt_vert":
                SetBobParamFromString(player, p, BobParam.Vert, value);
                return;
            case "cycle":
                SetBobParamFromString(player, p, BobParam.Cycle, value);
                return;
            case "up":
                SetBobParamFromString(player, p, BobParam.Up, value);
                return;
            case "params":
                SetBobParamFromString(player, p, BobParam.Params, value);
                return;
            case "shift":
                SetBobParamFromString(player, p, BobParam.ShiftLeft, value);
                return;
            case "shift_right":
                SetBobParamFromString(player, p, BobParam.ShiftRight, value);
                return;
            default:
                Reply(player, $"未知子项 {CC.Gold}{sub}{CC.White}，用法: {CC.Gold}!bob list{CC.White} / {CC.Gold}!bob 0|1{CC.White} / {CC.Gold}!bob lower 20");
                return;
        }
    }

    // ------------------------------------------------------------ 读写与回显

    private void SetBobEnabled(CCSPlayerController player, PlayerPrefs p, bool value)
    {
        p.Bob = value;
        SaveAndPush(player, p);
        player.PrintToChat($" {CC.Grey}cl_bob {Six(value)}");
    }

    private void SetBobParamFromString(CCSPlayerController player, PlayerPrefs p, BobParam param, string? raw)
    {
        if (raw == null || raw.Length == 0)
        {
            PrintBobParam(player, p, param);
            return;
        }

        if (param == BobParam.Params)
        {
            if (!TryParseOnOff(raw, out bool on))
            {
                Reply(player, $"cl_bob_params 只能是 0|1（1=自定义参数，0=CS:GO legacy 参数）");
                return;
            }

            p.BobParams = on;
            SaveAndPush(player, p);
            player.PrintToChat($" {CC.Grey}cl_bob_params {Six(on)}");
            return;
        }

        if (!double.TryParse(raw, NumberStyles.Float, CultureInfo.InvariantCulture, out double v))
        {
            Reply(player, $"参数需要数字，用法: {CC.Gold}!bob lower 20{CC.White}");
            return;
        }

        switch (param)
        {
            case BobParam.Lower:
                // 视频建议 5~35；仍保留 0~45 的完整可调范围
                p.Lower = Math.Clamp(v, 0.0, 45.0);
                break;
            case BobParam.Lat:
                p.Lat = Math.Clamp(v, 0.0, 2.0);
                break;
            case BobParam.Vert:
                p.Vert = Math.Clamp(v, 0.0, 2.0);
                break;
            case BobParam.Cycle:
                p.Cycle = Math.Clamp(v, 0.12, 2.0);
                break;
            case BobParam.Up:
                p.Up = Math.Clamp(v, 0.0, 1.0);
                break;
            case BobParam.ShiftLeft:
                p.ShiftLeft = Math.Clamp(v, 0.0, 3.0);
                break;
            case BobParam.ShiftRight:
                p.ShiftRight = Math.Clamp(v, 0.0, 3.0);
                break;
            default:
                return;
        }

        SaveAndPush(player, p);

        string name = ParamName(param);
        player.PrintToChat($" {CC.Grey}{name} {ParamValue(p, param):0.000000}");
    }

    private void SaveAndPush(CCSPlayerController player, PlayerPrefs p)
    {
        SavePrefs();
        PushToClient(player, p);
        PublishLink(player);
    }

    /// <summary>按视频控制台里的 7 行格式回显（6 位小数），顺序与 cl_bob 前缀查询一致。</summary>
    private void PrintBobListing(CCSPlayerController player, PlayerPrefs p)
    {
        foreach (var (name, value) in BobListing(p))
            player.PrintToChat($" {CC.Grey}{name} {value:0.000000}");

        Reply(player, $"用法 {CC.Gold}!bob 0|1{CC.White} · {CC.Gold}!bob lower 20{CC.White} · {CC.Gold}!bob lat 0.2{CC.White} · 建议 lower 5~35 / lat·vert 0.1~2");
    }

    private void PrintBobParam(CCSPlayerController player, PlayerPrefs p, BobParam param)
    {
        if (param == BobParam.Params)
        {
            player.PrintToChat($" {CC.Grey}cl_bob_params {Six(p.BobParams)}");
            return;
        }

        player.PrintToChat($" {CC.Grey}{ParamName(param)} {ParamValue(p, param):0.000000}");
    }

    private static IEnumerable<(string Name, double Value)> BobListing(PlayerPrefs p)
    {
        yield return ("cl_bob", p.Bob ? 1.0 : 0.0);
        yield return ("cl_bob_lower_amt", p.Lower);
        yield return ("cl_bob_params", p.BobParams ? 1.0 : 0.0);
        yield return ("cl_bobamt_lat", p.Lat);
        yield return ("cl_bobamt_vert", p.Vert);
        yield return ("cl_bobcycle", p.Cycle);
        yield return ("cl_bobup", p.Up);
    }

    private static string ParamName(BobParam param) => param switch
    {
        BobParam.Lower => "cl_bob_lower_amt",
        BobParam.Lat => "cl_bobamt_lat",
        BobParam.Vert => "cl_bobamt_vert",
        BobParam.Cycle => "cl_bobcycle",
        BobParam.Up => "cl_bobup",
        BobParam.Params => "cl_bob_params",
        BobParam.ShiftLeft => "cl_viewmodel_shift_left_amt",
        BobParam.ShiftRight => "cl_viewmodel_shift_right_amt",
        _ => "cl_bob"
    };

    private static double ParamValue(PlayerPrefs p, BobParam param) => param switch
    {
        BobParam.Lower => p.Lower,
        BobParam.Lat => p.Lat,
        BobParam.Vert => p.Vert,
        BobParam.Cycle => p.Cycle,
        BobParam.Up => p.Up,
        BobParam.Params => p.BobParams ? 1.0 : 0.0,
        BobParam.ShiftLeft => p.ShiftLeft,
        BobParam.ShiftRight => p.ShiftRight,
        _ => p.Bob ? 1.0 : 0.0
    };

    private static bool TryParseOnOff(string raw, out bool value)
    {
        switch (raw.ToLowerInvariant())
        {
            case "1" or "on" or "true" or "yes":
                value = true;
                return true;
            case "0" or "off" or "false" or "no":
                value = false;
                return true;
            default:
                value = false;
                return false;
        }
    }

    private static string Six(bool value) => (value ? 1.0 : 0.0).ToString("0.000000", CultureInfo.InvariantCulture);
}
