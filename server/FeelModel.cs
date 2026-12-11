namespace CSGOFeel;

/// <summary>
/// 每名玩家的"CS:GO 手感"配置。
/// 服务端只负责保存 / 下发，真正的晃动与枪口上扬由客户端执行
/// （客户端插件或 GUI 模拟器）。
/// </summary>
public sealed class PlayerPrefs
{
    public string Preset { get; set; } = "csgo";
    /// <summary>总开关。关闭后所有「CS:GO 手感」项一起停用。</summary>
    public bool Enabled { get; set; } = true;
    /// <summary>切枪动画：换枪时枪模先下沉再回弹（客户端执行，这里只开关与幅度）。</summary>
    public bool Qieqiang { get; set; } = true;
    /// <summary>客户端切枪动画的下沉幅度（viewmodel_offset 单位）。</summary>
    public double QieqiangAmount { get; set; } = 0.55;
    /// <summary>客户端切枪动画的回弹时长（秒）。</summary>
    public double QieqiangTime { get; set; } = 0.35;
    public bool Bob { get; set; } = true;
    public bool NewBob { get; set; }
    public double Lower { get; set; } = 21;
    public double Lat { get; set; } = 0.33;
    public double Vert { get; set; } = 0.14;
    public double Cycle { get; set; } = 0.98;
    /// <summary>cl_bobup：垂直晃动的「向上」占比，0.5 为对称。</summary>
    public double Up { get; set; } = 0.5;
    /// <summary>cl_bob_params：1 = 使用下面的自定义参数；0 = 回退到 CS:GO legacy 参数。</summary>
    public bool BobParams { get; set; } = true;
    public double ShiftLeft { get; set; } = 1.5;
    public double ShiftRight { get; set; } = 0.75;
    public bool Shangyang { get; set; } = true;
    public bool ViewmodelRecoil { get; set; } = true;
    public int PunchDecay { get; set; } = 18;
    public double Scale { get; set; } = 1.0;

    public static PlayerPrefs FromPreset(string preset) => preset switch
    {
        "pro" => new PlayerPrefs
        {
            Preset = "pro", Lower = 5, Lat = 0.1, Vert = 0.1,
            ShiftLeft = 0.5, ShiftRight = 0.25
        },
        "cs2" => new PlayerPrefs
        {
            Preset = "cs2", NewBob = true, Lower = 12, Lat = 0.3, Vert = 0.2, Cycle = 1.0
        },
        // 视频 BV1zZJZ67ELZ 控制台里实际显示的参数组合（20 / .2 / .2 / .98 / .5）
        "video" => new PlayerPrefs
        {
            Preset = "video", Bob = true, BobParams = true,
            Lower = 20, Lat = 0.2, Vert = 0.2, Cycle = 0.98, Up = 0.5
        },
        "off" => new PlayerPrefs
        {
            Preset = "off", Bob = false, Qieqiang = false,
            Shangyang = false, ViewmodelRecoil = false
        },
        _ => new PlayerPrefs { Preset = "csgo" }
    };
}
