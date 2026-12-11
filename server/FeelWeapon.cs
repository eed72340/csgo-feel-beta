using CounterStrikeSharp.API;
using CounterStrikeSharp.API.Core;

namespace CSGOFeel;

internal enum FeelWeaponClass : uint
{
    Unknown = 0,
    Rifle = 1,
    Smg = 2,
    Pistol = 3,
    Sniper = 4,
    Shotgun = 5,
    Lmg = 6,
    Knife = 7,
    Grenade = 8,
    C4 = 9
}

internal readonly record struct WeaponTelemetry(
    uint ClassId, uint Flags, float NextAttackDt,
    float DeployRemaining, float CycleTime, uint AnimHash, uint SwitchFlags);

[System.Runtime.Versioning.SupportedOSPlatform("windows")]
internal static class FeelWeaponInfo
{
    public const uint FlagAuto = 1u << 0;
    public const uint FlagBolt = 1u << 1;
    public const uint FlagShotgun = 1u << 2;
    public const uint FlagPistol = 1u << 3;
    /// <summary>刀 / 投掷物 / C4：客户端不做开火上扬预测。</summary>
    public const uint FlagNoRecoil = 1u << 4;
    /// <summary>本帧成功读到 m_flNextPrimaryAttack，<c>nextAttackDt</c> 才可信。</summary>
    public const uint FlagHasNextAttack = 1u << 7;
    public const uint FlagEmpty = 1u << 8;
    public const uint FlagReloading = 1u << 9;

    // switchFlags：deploy / reload 的瞬时状态，客户端切换状态机直接消费。
    public const uint SwitchReloading = 1u << 0;
    public const uint SwitchDeploying = 1u << 1;
    public const uint SwitchHasDeployTiming = 1u << 2;
    public const uint SwitchHasCycleTime = 1u << 3;

    // 分类结果缓存。
    //
    // 分类只取决于武器的 designer name，而 name 在一把枪的生命周期里不变。
    // 原来每 tick 都要 ToLowerInvariant（分配）+ 截 "weapon_" 前缀（再分配）
    // + 跑完整条 if/else 比较链。现在按原始 name 缓存：同样的 name 必然得到同样的分类，
    // 所以复用是等价的；name 变了就重新分类。
    private static string? _cachedName;
    private static uint _cachedClassId;
    private static uint _cachedFlags;

    /// <summary>
    /// 读武器上下文。<paramref name="pawn"/> 由调用方解析一次后传入，
    /// 不再从 controller 上重复取（每次取 CHandle 都会分配一个新的包装对象）。
    /// </summary>
    public static WeaponTelemetry Read(CCSPlayerPawn? pawn, float lastSwitchTime)
    {
        if (pawn == null || !pawn.IsValid) return default;

        var weapon = pawn.WeaponServices?.ActiveWeapon?.Value;
        if (weapon == null || !weapon.IsValid) return default;
        var baseWeapon = weapon is CCSWeaponBase w ? w : null;

        string? name = weapon.DesignerName;
        uint classId;
        uint flags;
        if (!string.Equals(name, _cachedName, StringComparison.Ordinal))
        {
            _cachedName = name;
            Classify(Normalize(name), out _cachedClassId, out _cachedFlags);
        }
        classId = _cachedClassId;
        flags = _cachedFlags;

        uint switchFlags = 0;
        float nextDt = 0.0f;
        float deployRemaining = 0.0f;

        try
        {
            int clip = weapon.Clip1;
            if (clip <= 0) flags |= FlagEmpty;
        }
        catch (Exception)
        {
            // Clip1 在换枪 / 实体销毁的瞬间可能抛异常：当作「未知」，不影响其它字段。
        }

        try
        {
            if (baseWeapon != null && baseWeapon.InReload) switchFlags |= SwitchReloading;
        }
        catch (Exception)
        {
            // 实体悬空时忽略。
        }

        // CS2 用 tick 记攻击时间，不再有 CS:GO 的 m_flNextPrimaryAttack。
        // TickRatio 是 tick 内的亚 tick 比例，0~1；用 Server.TickInterval 折算成秒。
        try
        {
            int nextTick = weapon.NextPrimaryAttackTick;
            float ratio = weapon.NextPrimaryAttackTickRatio;
            if (float.IsFinite(ratio))
            {
                int delta = nextTick - Server.TickCount;
                // An expired tick has no remaining fractional cooldown.
                float dt = delta < 0 ? 0.0f : (delta + Math.Clamp(ratio, 0.0f, 1.0f)) * Server.TickInterval;
                if (float.IsFinite(dt) && dt <= 5.0f)
                {
                    nextDt = dt;
                    flags |= FlagHasNextAttack;
                }
            }
        }
        catch (Exception)
        {
            // 读不到就不给冷却信息，客户端退回「开火计数回执」路径。
        }

        float cycleTime = 0.0f;
        string animExtension = string.Empty;
        try
        {
            var vdata = weapon.VData;
            if (vdata is CCSWeaponBaseVData gun)
            {
                var cycle = gun.CycleTime;
                if (cycle != null && cycle.Values.Length > 0)
                {
                    float value = cycle.Values[0];
                    if (float.IsFinite(value) && value > 0.0f && value < 2.0f)
                    {
                        cycleTime = value;
                        switchFlags |= SwitchHasCycleTime;
                    }
                }

                if (gun.AnimClass is { Length: > 0 } ext) animExtension = ext;
            }
        }
        catch (Exception)
        {
            // VData 未就绪（刚换上 / 正在销毁）时忽略，客户端用武器分类兜底。
        }

        // 这个 API 版本没有 LastDeployTime；deploy 阶段用「刚切过枪 + 攻击仍被锁」
        // 来判定。剩余时间直接用 nextDt（deploy 锁与 next-attack 锁是同一把）。
        if (lastSwitchTime > 0.0f && nextDt > 0.0f)
        {
            float age = Server.CurrentTime - lastSwitchTime;
            if (float.IsFinite(age) && age >= 0.0f && age < 2.0f)
            {
                switchFlags |= SwitchDeploying | SwitchHasDeployTiming;
                deployRemaining = nextDt;
            }
        }

        return new WeaponTelemetry(classId, flags, nextDt, deployRemaining, cycleTime,
            AnimHash(animExtension, name), switchFlags);
    }

    /// <summary>动画类名哈希：客户端用同一算法把 ini 里的 profile 键对上。</summary>
    private static uint AnimHash(string animExtension, string? designerName)
    {
        string seed = animExtension.Length > 0 ? animExtension : Normalize(designerName);
        uint hash = 2166136261u;
        foreach (char c in seed)
        {
            hash ^= (uint)c;
            hash *= 16777619u;
        }
        return hash;
    }

    private static string Normalize(string? designerName)
    {
        if (string.IsNullOrEmpty(designerName)) return string.Empty;
        string name = designerName.ToLowerInvariant();
        return name.StartsWith("weapon_", StringComparison.Ordinal)
            ? name["weapon_".Length..]
            : name;
    }

    private static void Classify(string name, out uint classId, out uint flags)
    {
        flags = 0;

        if (name.Length == 0)
        {
            classId = (uint)FeelWeaponClass.Unknown;
            return;
        }

        if (name.Contains("knife", StringComparison.Ordinal) ||
            name.Contains("bayonet", StringComparison.Ordinal))
        {
            classId = (uint)FeelWeaponClass.Knife;
            flags |= FlagNoRecoil;
            return;
        }

        if (name is "c4" or "weapon_c4")
        {
            classId = (uint)FeelWeaponClass.C4;
            flags |= FlagNoRecoil;
            return;
        }

        if (IsGrenade(name))
        {
            classId = (uint)FeelWeaponClass.Grenade;
            flags |= FlagNoRecoil;
            return;
        }

        if (name is "awp" or "ssg08" or "scar20" or "g3sg1")
        {
            classId = (uint)FeelWeaponClass.Sniper;
            if (name is "awp" or "ssg08") flags |= FlagBolt;
            if (name is "scar20" or "g3sg1") flags |= FlagAuto;
            return;
        }

        if (name is "nova" or "xm1014" or "sawedoff" or "mag7")
        {
            classId = (uint)FeelWeaponClass.Shotgun;
            flags |= FlagShotgun;
            return;
        }

        if (name is "m249" or "negev")
        {
            classId = (uint)FeelWeaponClass.Lmg;
            flags |= FlagAuto;
            return;
        }

        if (name is "glock" or "usp_silencer" or "hkp2000" or "p2000" or "p250"
            or "fiveseven" or "tec9" or "cz75a" or "elite" or "deagle" or "revolver")
        {
            classId = (uint)FeelWeaponClass.Pistol;
            flags |= FlagPistol;
            if (name is "fiveseven" or "tec9" or "cz75a" or "glock" or "elite")
                flags |= FlagAuto;
            return;
        }

        if (IsSmg(name))
        {
            classId = (uint)FeelWeaponClass.Smg;
            flags |= FlagAuto;
            return;
        }

        if (IsRifle(name))
        {
            classId = (uint)FeelWeaponClass.Rifle;
            if (name is "ak47" or "m4a4" or "m4a1" or "m4a1_silencer"
                or "galilar" or "famas" or "aug" or "sg556" or "sg553")
                flags |= FlagAuto;
            return;
        }

        classId = (uint)FeelWeaponClass.Unknown;
    }

    private static bool IsGrenade(string name) =>
        name is "fraggrenade" or "flashbang" or "smokegrenade" or "molotov"
            or "incgrenade" or "decoy" or "tagrenade" or "snowball" or "breachcharge";

    private static bool IsSmg(string name) =>
        name is "mp9" or "mp7" or "mp5sd" or "mac10" or "ump45" or "p90" or "bizon";

    private static bool IsRifle(string name) =>
        name is "ak47" or "m4a4" or "m4a1" or "m4a1_silencer" or "galilar"
            or "famas" or "aug" or "sg556" or "sg553";
}
