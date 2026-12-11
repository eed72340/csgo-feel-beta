"""交叉校验客户端的武器分类表与 CS2 真实 items_game.txt。

只读 CS2 的 scripts/items/items_game.txt（先用 Vpk 从 pak01_dir.vpk 抽出），
按每条武器的 `prefab`(weapon_xxx_prefab) 归类，再和 client/src/weapon_catalog.cpp
里硬编码的 ClassifyWeapon() 对比，列出真正会出问题的差异：

  ❌ 未分类：CS2 有这把武器，客户端却返回 Unknown（切枪完全不做下沉）
  ⚠ 分类不同：客户端给了错的类（下沉幅度/时长都按错的类走）

用法：
    python tools/legacy_anim/check_items_game.py
"""
from __future__ import annotations

import sys
from pathlib import Path

ITEMS = Path(__file__).with_name("items_game.txt")

# ---- 客户端 ClassifyWeapon() 的硬编码分类（须与 client/src/weapon_catalog.cpp 同步）----
CLIENT: dict[int, str] = {}
for _i in list(range(500, 600)) + [42, 59]:
    CLIENT[_i] = "Knife"
for _i in range(43, 49):
    CLIENT[_i] = "Grenade"
CLIENT[49] = "C4"
for _i in (9, 11, 37, 39):
    CLIENT[_i] = "Sniper"
for _i in (25, 27, 29, 35):
    CLIENT[_i] = "Shotgun"
for _i in (14, 28):
    CLIENT[_i] = "Lmg"
for _i in (17, 19, 23, 24, 26, 33, 34):
    CLIENT[_i] = "Smg"
for _i in (1, 2, 3, 4, 30, 32, 36, 40, 61, 63, 64):
    CLIENT[_i] = "Pistol"
for _i in (7, 8, 10, 13, 16, 38, 60):
    CLIENT[_i] = "Rifle"

# ---- prefab 名 -> 期望的武器类 ----
PREFAB_CLASS = {
    # 步枪
    "ak47": "Rifle", "aug": "Rifle", "famas": "Rifle", "galilar": "Rifle",
    "m4a1": "Rifle", "m4a1_silencer": "Rifle", "sg556": "Rifle", "sg553": "Rifle",
    # 冲锋枪
    "bizon": "Smg", "mac10": "Smg", "mp5sd": "Smg", "mp7": "Smg", "mp9": "Smg",
    "p90": "Smg", "ump45": "Smg",
    # 手枪
    "cz75a": "Pistol", "deagle": "Pistol", "elite": "Pistol", "fiveseven": "Pistol",
    "glock": "Pistol", "hkp2000": "Pistol", "p2000": "Pistol", "p250": "Pistol",
    "revolver": "Pistol", "tec9": "Pistol", "usp_silencer": "Pistol",
    # 狙击
    "awp": "Sniper", "g3sg1": "Sniper", "scar20": "Sniper", "ssg08": "Sniper",
    # 霰弹
    "mag7": "Shotgun", "nova": "Shotgun", "sawedoff": "Shotgun", "xm1014": "Shotgun",
    # 机枪
    "m249": "Lmg", "negev": "Lmg",
    # 刀
    "knife": "Knife", "bayonet": "Knife", "knife_karambit": "Knife",
    # 投掷物
    "flashbang": "Grenade", "hegrenade": "Grenade", "incgrenade": "Grenade",
    "molotov": "Grenade", "decoy": "Grenade", "smokegrenade": "Grenade",
    # C4 / 电击枪
    "c4": "C4", "taser": "Unknown",
}


def prefab_class(prefab: str) -> str | None:
    """weapon_ak47_prefab -> Rifle；不认识返回 None。"""
    if not prefab.startswith("weapon_") or not prefab.endswith("_prefab"):
        return None
    stem = prefab[len("weapon_"):-len("_prefab")]
    if stem in PREFAB_CLASS:
        return PREFAB_CLASS[stem]
    # 弯刀/匕首一类的饰品刀
    if "knife" in stem or stem.startswith("bayonet"):
        return "Knife"
    return None


def tokenize(text: str):
    i, n = 0, len(text)
    while i < n:
        c = text[i]
        if c in " \t\r\n":
            i += 1
        elif text.startswith("//", i):
            j = text.find("\n", i)
            i = n if j < 0 else j + 1
        elif c in "{}":
            yield c
            i += 1
        elif c == '"':
            j, buf = i + 1, []
            while j < n:
                if text[j] == "\\" and j + 1 < n:
                    buf.append(text[j + 1])
                    j += 2
                elif text[j] == '"':
                    break
                else:
                    buf.append(text[j])
                    j += 1
            yield "".join(buf)
            i = j + 1
        else:
            j = i
            while j < n and text[j] not in ' \t\r\n{}"':
                j += 1
            yield text[i:j]
            i = j


def parse_items(text: str) -> dict:
    """完整递归解析 KV1，返回 items_game -> items 下的 itemDefIndex -> node。

    必须做真正的递归下降：items 节点里嵌着 attributes / prefabs 等子块，
    任何「按层偷懒」的扫描都会在第一个子块的 } 处错位。
    """
    toks = list(tokenize(text))
    pos = 0

    def value():
        """读一个值：字符串或 { ... } 块。"""
        nonlocal pos
        if pos >= len(toks):
            return None
        if toks[pos] != "{":
            v = toks[pos]
            pos += 1
            return v
        return block()

    def pairs() -> dict:
        """连续读 key value 对，直到遇到 } 或 EOF。"""
        nonlocal pos
        node: dict = {}
        while pos < len(toks):
            if toks[pos] == "}":
                pos += 1
                return node
            key = toks[pos]
            pos += 1
            val = value()
            # items_game.txt 里有多个同名块（多个 "items"），后写的会盖掉前面的。
            # 保留条目最多的那个，那才是主表。
            if key in node and isinstance(node[key], dict) and isinstance(val, dict):
                if len(val) > len(node[key]):
                    node[key] = val
            else:
                node[key] = val
        return node

    def block() -> dict:
        """当前 toks[pos] 应为 {。"""
        nonlocal pos
        pos += 1  # 跳过 {
        return pairs()

    # 整个文件是 key value 对序列（第一个 token 是 "items_game"，不是 {）。
    root = pairs()
    if not isinstance(root, dict):
        raise SystemExit("items_game.txt 解析失败")
    items = root.get("items_game", {}).get("items", {})
    if not isinstance(items, dict):
        raise SystemExit("items_game.txt 里找不到 items_game/items")
    return items


def main() -> None:
    if not ITEMS.is_file():
        raise SystemExit(
            f"缺少 {ITEMS}\n"
            "先抽出：python -c \"from vpk import Vpk;from pathlib import Path;"
            "Path('items_game.txt').write_bytes(Vpk(Path(r'E:/SteamLibrary/steamapps/common/"
            "Counter-Strike Global Offensive/game/csgo/pak01_dir.vpk'))"
            ".read('scripts/items/items_game.txt'))\""
        )

    items = parse_items(ITEMS.read_text(encoding="utf-8", errors="replace"))

    rows: list[tuple[int, str, str]] = []
    for key, node in items.items():
        if not key.isdigit() or not isinstance(node, dict):
            continue
        prefab = node.get("prefab", "")
        if not isinstance(prefab, str):
            continue
        expect = prefab_class(prefab)
        if expect is None:
            continue
        name = node.get("name", "")
        rows.append((int(key), name if isinstance(name, str) else "", expect))
    rows.sort()

    print(f"CS2 可识别武器：{len(rows)} 把\n")
    print(f"{'idx':>4}  {'name':<26} {'期望':<8} {'客户端':<9} 结论")
    print("-" * 74)

    missing, mismatch = [], []
    for idx, name, expect in rows:
        got = CLIENT.get(idx, "Unknown")
        if got == expect:
            verdict = "ok"
        elif got == "Unknown":
            verdict = "未分类"
            missing.append((idx, name, expect))
        else:
            verdict = "分类不同"
            mismatch.append((idx, name, expect, got))
        print(f"{idx:>4}  {name:<26} {expect:<8} {got:<9} {verdict}")

    print()
    if missing:
        print(f"CS2 有但客户端未分类（{len(missing)} 把，切枪完全不会下沉）：")
        for idx, name, expect in missing:
            print(f"  {idx:>4}  {name:<26} 应为 {expect}")
    if mismatch:
        print(f"分类与 CS2 不同（{len(mismatch)} 把）：")
        for idx, name, expect, got in mismatch:
            print(f"  {idx:>4}  {name:<26} CS2={expect} 客户端={got}")
    if not missing and not mismatch:
        print("客户端分类表与 CS2 items_game 完全一致")

    # 客户端写了但 CS2 已不存在的索引（历史遗留，不致命但要清）
    live = {r[0] for r in rows}
    stale = sorted(set(CLIENT) - live)
    if stale:
        print(f"\n客户端有、CS2 items_game 里没有的索引（{len(stale)} 个，可能是回收/改名）：")
        print("  " + ", ".join(
            f"{i}={CLIENT[i]}" for i in stale if i < 500
        ))

    sys.exit(1 if (missing or mismatch) else 0)


if __name__ == "__main__":
    main()
