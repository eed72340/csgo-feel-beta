using CounterStrikeSharp.API.Core;
using CounterStrikeSharp.API.Modules.Commands;

namespace CSGOFeel;

/// <summary>
/// 统一的 <c>!feel</c> / <c>css_feel</c> 入口。
/// 子命令都转调现有模块，不新增配置或下发通道：
///   preset / diag / bob / qieqiang / shangyang / recoil / reset。
/// </summary>
public sealed partial class CSGOFeelPlugin
{
    private void RegisterFeelCommands()
    {
        AddCommand("css_feel", "手感总命令: css_feel [preset|diag|bob|qieqiang|shangyang|recoil|reset]", OnFeelConsoleCommand);
    }

    private void OnFeelConsoleCommand(CCSPlayerController? player, CommandInfo info)
    {
        if (player == null || !player.IsValid) return;

        if (info.ArgCount <= 1)
        {
            PrintCsgoConfig(player, GetPrefs(player));
            return;
        }

        string sub = info.GetArg(1).ToLowerInvariant();
        string rest = info.ArgCount >= 3
            ? string.Join(' ', Enumerable.Range(2, info.ArgCount - 2).Select(info.GetArg))
            : string.Empty;

        if (!DispatchFeel(player, sub, rest))
        {
            // 纯数字/开关值仍然当作总开关，和聊天里的 !feel 0|1 保持一致。
            if (TryReadToggle(info, 1, GetPrefs(player).Enabled, out bool value))
                SetFeel(player, value, "console");
            else
                Reply(player, $"用法 {CC.Gold}!feel preset video{CC.White} · {CC.Gold}!feel diag{CC.White} · {CC.Gold}!feel test{CC.White} · {CC.Gold}!feel bob list{CC.White}");
        }
    }

    /// <summary>聊天 <c>!feel</c>：只有识别到子命令才接手，否则退回总开关。</summary>
    private bool TryDispatchFeelChat(CCSPlayerController player, string arg)
    {
        string[] parts = arg.Split(' ', StringSplitOptions.RemoveEmptyEntries | StringSplitOptions.TrimEntries);
        if (parts.Length == 0) return false;

        string sub = parts[0].ToLowerInvariant();
        string rest = parts.Length >= 2 ? string.Join(' ', parts.Skip(1)) : string.Empty;
        return DispatchFeel(player, sub, rest);
    }

    private bool DispatchFeel(CCSPlayerController player, string sub, string rest)
    {
        var p = GetPrefs(player);

        switch (sub)
        {
            case "preset":
                if (rest.Length == 0)
                {
                    Reply(player, $"当前预设 {CC.Gold}{PresetName(p.Preset)}{CC.White}，可用: csgo / pro / cs2 / video / off");
                    return true;
                }
                TryApplyPreset(player, rest.ToLowerInvariant());
                return true;

            case "diag":
                PrintCsgoDiagnostics(player, p);
                return true;

            case "bob":
                HandleBobChat(player, rest);
                return true;

            case "qieqiang":
                if (rest.Length == 0)
                {
                    Reply(player, $"切枪 {Flag(p.Qieqiang)}");
                    return true;
                }
                SetQieqiang(player, ReadChatToggle(rest, p.Qieqiang), "feel");
                return true;

            case "shangyang":
                SetShangyang(player, rest.Length == 0 ? !p.Shangyang : ReadChatToggle(rest, p.Shangyang));
                return true;

            case "recoil":
                SetViewmodelRecoil(player, rest.Length == 0 ? !p.ViewmodelRecoil : ReadChatToggle(rest, p.ViewmodelRecoil));
                return true;

            case "reset":
                // 回到插件默认（CS:GO legacy 参数）。不是 CS2 出厂值，回显里会说明。
                TryApplyPreset(player, "csgo");
                return true;

            case "test":
                HandleFeelTest(player, rest);
                return true;

            default:
                return false;
        }
    }

    private void SetShangyang(CCSPlayerController player, bool value)
    {
        var p = GetPrefs(player);
        p.Shangyang = value;
        SavePrefs();
        PushToClient(player, p);
        PublishLink(player);
        Reply(player, $"cs_go_shangyang = {(value ? "1" : "0")}（枪口上扬{(value ? "已恢复" : "已关闭")}）");
    }

    private void SetViewmodelRecoil(CCSPlayerController player, bool value)
    {
        var p = GetPrefs(player);
        p.ViewmodelRecoil = value;
        SavePrefs();
        PushToClient(player, p);
        PublishLink(player);
        Reply(player, $"viewmodel_recoil = {(value ? "1" : "0")}（枪模上扬{(value ? "已恢复" : "已关闭")}）");
    }
}
