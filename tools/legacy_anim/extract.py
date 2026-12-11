"""从本地 CS:GO legacy 的 pak01_dir.vpk 抽取切枪动画关键字段。

产出（全部落在 tools/legacy_anim/ 下，不碰游戏目录）：
  mdl/<model>.mdl        全部 v_*.mdl 的独立副本（2.7MB，便于离线复核/再解析）
  legacy_anim.json       逐模型关键字段 + 原始 sequence 汇总
  ../../client/src/legacy_anim_data.h   生成的头文件，供 weapon_catalog.cpp 查表

只读：不写游戏目录、不执行游戏二进制、不改 Steam 文件。

关键定义
--------
sec     = (numframes - 1) / fps，首帧到末帧的跨距；不是「可开火时间」。
amount  不在这里推导。包围盒高度受姿势影响极大（MP5-SD 77 vs MP9 21.7），
        用它当「下沉深度」的代理会引入姿势噪声，所以 amount 仍由
        weapon_catalog.cpp 的逐类基准给出，这里只提供实测 duration。
"""
from __future__ import annotations

import json
import re
import sys
from pathlib import Path

sys.path.insert(0, str(Path(__file__).parent))
from mdl import Mdl          # noqa: E402
from vpk import Vpk          # noqa: E402

HERE = Path(__file__).resolve().parent
REPO = HERE.parent.parent
LEGACY = Path(r'E:\SteamLibrary\steamapps\common\csgo legacy')

# 模型名 -> (itemDefIndex, 中文名)。索引以 CS:GO/CS2 的 m_iItemDefinitionIndex 为准。
# 注意：37=SCAR-20, 38=SG 553, 39=SSG 08。
MODEL_INDEX = {
    # 步枪
    'v_rif_ak47': (7, 'AK-47'),
    'v_rif_aug': (8, 'AUG'),
    'v_rif_famas': (10, 'FAMAS'),
    'v_rif_galilar': (13, 'Galil AR'),
    'v_rif_m4a1': (16, 'M4A4'),
    'v_rif_sg556': (38, 'SG 553'),
    'v_rif_m4a1_s': (60, 'M4A1-S'),
    # 冲锋枪
    'v_smg_mac10': (17, 'MAC-10'),
    'v_smg_p90': (19, 'P90'),
    'v_smg_mp5sd': (23, 'MP5-SD'),
    'v_smg_ump45': (24, 'UMP-45'),
    'v_smg_bizon': (26, 'PP-Bizon'),
    'v_smg_mp7': (33, 'MP7'),
    'v_smg_mp9': (34, 'MP9'),
    # 手枪
    'v_pist_deagle': (1, 'Desert Eagle'),
    'v_pist_elite': (2, 'Dual Berettas'),
    'v_pist_fiveseven': (3, 'Five-SeveN'),
    'v_pist_glock18': (4, 'Glock-18'),
    'v_pist_tec9': (30, 'Tec-9'),
    'v_pist_hkp2000': (32, 'P2000'),
    'v_pist_p250': (36, 'P250'),
    'v_pist_cz_75': (63, 'CZ75-Auto'),
    'v_pist_revolver': (64, 'R8 Revolver'),
    # 狙击
    'v_snip_awp': (9, 'AWP'),
    'v_snip_g3sg1': (11, 'G3SG1'),
    'v_snip_scar20': (37, 'SCAR-20'),
    'v_snip_ssg08': (39, 'SSG 08'),
    # 霰弹
    'v_shot_xm1014': (25, 'XM1014'),
    'v_shot_mag7': (27, 'MAG-7'),
    'v_shot_sawedoff': (29, 'Sawed-Off'),
    'v_shot_nova': (35, 'Nova'),
    # 机枪
    'v_mach_m249para': (14, 'M249'),
    'v_mach_negev': (28, 'Negev'),
    # 近战：draw 动画在 *_anim 模型上，本体模型没有 ACT_VM_DRAW
    'v_ct_knife_anim': (42, 'Knife (CT)'),
    'v_t_knife_anim': (59, 'Knife (T)'),
    # 投掷物
    'v_eq_flashbang': (43, 'Flashbang'),
    'v_eq_fraggrenade': (44, 'HE Grenade'),
    'v_eq_smokegrenade': (45, 'Smoke Grenade'),
    'v_eq_molotov': (46, 'Molotov'),
    'v_eq_decoy': (47, 'Decoy'),
    'v_eq_incendiarygrenade': (48, 'Incendiary'),
}

# 切枪动画 activity 优先级（越靠前越优先）。
DRAW_ACTIVITIES = [
    'ACT_VM_DRAW',
    'ACT_VM_DRAW_EMPTY',
    'ACT_VM_DRAW_SILENCED',
    'ACT_VM_DRAW_DEPLOYED',
]

MODEL_RE = re.compile(r'models/weapons/(v_[^/]+)\.mdl')


def pick_draw(seqs):
    for act in DRAW_ACTIVITIES:
        for s in seqs:
            if s['activity'] == act and s['numframes'] > 1 and s['fps'] > 0:
                return s
    return None


def main() -> int:
    dirvpk = LEGACY / 'csgo' / 'pak01_dir.vpk'
    if not dirvpk.exists():
        print(f'legacy VPK not found: {dirvpk}', file=sys.stderr)
        return 1

    vpk = Vpk(dirvpk)
    models = sorted(m.group(1) for p in vpk.entries if (m := MODEL_RE.fullmatch(p)))
    print(f'{len(models)} 个 viewmodel')

    outdir = HERE / 'mdl'
    outdir.mkdir(parents=True, exist_ok=True)
    for old in outdir.glob('*.mdl'):
        old.unlink()

    records = []
    for stem in models:
        path = f'models/weapons/{stem}.mdl'
        try:
            data = vpk.read(path)
            m = Mdl(data)
        except Exception as exc:  # 损坏/版本不支持时跳过，不中断整批
            print(f'  skip {stem}: {exc}', file=sys.stderr)
            continue

        (outdir / f'{stem}.mdl').write_bytes(data)

        seqs = m.sequences()
        draw = pick_draw(seqs)
        idx, cn = MODEL_INDEX.get(stem, (0, ''))
        rec = {
            'model': stem,
            'source': path,
            'bytes': len(data),
            'mdlVersion': m.version,
            'sequences': len(seqs),
            'itemDefIndex': idx,
            'cn': cn,
            'draw': None,
        }
        if draw:
            rec['draw'] = {
                'activity': draw['activity'],
                'numframes': draw['numframes'],
                'fps': draw['fps'],
                'sec': draw['sec'],
                'bbheight': draw['bbheight'],
            }
        records.append(rec)

    table = {}
    for r in records:
        d = r['draw']
        if not d or r['itemDefIndex'] == 0:
            continue
        if r['itemDefIndex'] in table:
            print(f'  WARN duplicate itemDef {r["itemDefIndex"]}: '
                  f'{r["model"]} vs {table[r["itemDefIndex"]]["model"]}', file=sys.stderr)
            continue
        table[r['itemDefIndex']] = {
            'cn': r['cn'],
            'model': r['model'],
            'activity': d['activity'],
            'numframes': d['numframes'],
            'fps': d['fps'],
            'sec': d['sec'],
            'bbheight': d['bbheight'],
        }

    missing = sorted(set(MODEL_INDEX.values()) - {(k, v['cn']) for k, v in table.items()})
    doc = {
        'source': str(dirvpk),
        'note': 'sec=(numframes-1)/fps；amount 不在本文件推导。',
        'models': records,
        'byItemDef': {str(k): table[k] for k in sorted(table)},
        'unresolved': [{'itemDefIndex': i, 'cn': n} for i, n in missing],
    }
    (HERE / 'legacy_anim.json').write_text(
        json.dumps(doc, ensure_ascii=False, indent=1), encoding='utf-8')

    write_header(table)
    print(f'已写出 {len(records)} 条模型记录，{len(table)} 条进查表，'
          f'{len(missing)} 条无数据')
    for i, n in missing:
        print(f'  无数据: {i:3d} {n}')
    return 0


def write_header(table):
    hdr = REPO / 'client' / 'src' / 'legacy_anim_data.h'
    order = sorted(table)
    lines = [
        '// 由 tools/legacy_anim/extract.py 生成，勿手改。',
        '// 数据来源：本地 CS:GO legacy csgo/pak01_dir.vpk 的 models/weapons/v_*.mdl，',
        '//           取 ACT_VM_DRAW 序列的 numframes 与 fps。',
        '// sec = (numframes - 1) / fps，是首帧到末帧跨距，不是可开火时间。',
        '#pragma once',
        '',
        '#include <cstdint>',
        '#include <cstddef>',
        '',
        'namespace feel',
        '{',
        'namespace legacy',
        '{',
        'struct DrawAnim',
        '{',
        '    uint16_t itemDefIndex;',
        '    uint16_t numframes;',
        '    float fps;',
        '    float sec;',
        '};',
        '',
        f'inline constexpr DrawAnim kDrawAnims[{len(order)}] = {{',
    ]
    for idx in order:
        v = table[idx]
        lines.append(
            f'    {{{idx}, {v["numframes"]}, {v["fps"]:.1f}f, {v["sec"]:.3f}f}},'
            f' // {v["model"]} {v["cn"]}')
    lines += [
        '};',
        '',
        f'inline constexpr std::size_t kDrawAnimCount = {len(order)};',
        '} // namespace legacy',
        '} // namespace feel',
        '',
    ]
    hdr.write_text('\n'.join(lines), encoding='utf-8')
    print(f'已生成 {hdr}')


if __name__ == '__main__':
    raise SystemExit(main())
