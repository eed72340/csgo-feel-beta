#pragma once

// hook_targets.h —— 锚点发现器。
//
// 为什么不维护字节特征码：
//   client.dll 39MB、每次更新重编，prologue 在全文件里重复到无意义（"40 53 48 83 EC 20" 能匹配上千处）。
//   但**数据字段偏移**是有信息量的：它由结构体布局决定，而且现在由 schema 描述符
//   随 build 自动解析（`schema_offsets.*`），不再依赖写死的常量。
//   所以锚点 = 「哪个函数访问过 [reg+该字段偏移]」。这是可利用的强证据：
//     - eyeAngles 全文件只有 2 个函数碰过（实测某 build：6 次命中 / 2 个函数）
//     - clip / inReload 各约 9 个函数
//   命中越少 → 锚点越可信；多个 offset 交叉命中 → 更强。
//
// 本地实测（`D:\code\_tmp_video\pe-scan.mjs` 扫 client.dll，stamp 0x6AE91E98）。
// 注意：下面的命中数是旧 build 的；偏移本身随 build 变，必须用运行时解析值：
//   0x3588 eyeAngles hits=6  funcs=2   (0xc72490 x5, 0xc60b40 x1)
//   0x1488 itemDef    hits=5  funcs=4
//   0x1924 clip       hits=15 funcs=9
//   0x1A38 inReload   hits=24 funcs=9
//   0x3EC  flags      hits=65 funcs=36
//   0x3F4  velocity   hits=373 funcs=297   ← 只能当辅助特征，不能单独当锚点

#include <cstdint>
#include <string>
#include <vector>

namespace feel::hook
{
// 注意：这里**不再提供**写死的 pawn 字段偏移。
// 偏移一律从 GameStateOffsets()（schema 描述符解析结果）取，
// 否则 build 更新后锚点会全盘错位，而且错得不会报错。

struct Candidate
{
    uintptr_t function = 0;   // 函数起点（回溯填充得到，可能偏一点）
    size_t size = 0;          // 函数体大小（到 0xCC 填充为止）
    int hits = 0;             // 该 offset 在函数体内出现次数
    int distinct = 0;         // 同时碰到的「已知 pawn 字段」数量
    std::string touched;      // 命中的字段名列表，用于日志取证

    int Score() const { return hits * 2 + distinct * 3 + (size >= 64 ? 2 : 0); }
    std::string Describe() const;
};

// 扫 client.dll 的 .text，找出所有对 [reg+offset] 做过访存的函数，按函数分组。
std::vector<Candidate> FindByOffset(uint32_t offset, size_t maxCandidates = 16);

// 交集：只保留同时访问了 required 里所有 offset 的函数（最强锚点）。
std::vector<Candidate> FindByAllOffsets(const std::vector<uint32_t>& required,
                                        size_t maxCandidates = 8);

// 取一个锚点。找不到 / 有多个同分候选 → 返回 function=0 并打日志（fail-closed）。
Candidate PickAnchor(const char* purpose, const std::vector<uint32_t>& required, int minScore = 5);

// 把一个帧内被调用一次的虚函数槽探出来（见 SlotProber）。
const char* PawnOffsetName(uint32_t offset);

} // namespace feel::hook
