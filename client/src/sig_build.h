#pragma once

// sig_build.h —— 从一段机器码生成「能唯一命中」的字节签名，并做唯一性验证。
//
// 为什么需要它：CreateMove 在 39MB 的 client.dll 里没有稳定特征码，
// 因为它没有唯一可识别的指令序列（同类栈帧序言遍地都是）。可行的做法是
// 「交互式签名」——先靠结构锚点（字符串引用、vtable、调用关系）定位候选，
// 人工确认一个，再由本模块把函数开头一段机器码转成签名，并当场验证：
//   * 打得进（能匹配回原地址）
//   * 唯一（整个 .text 里只有一处命中）
//   * 打野合理（相对寻址/立即数必须打野，否则换版本立刻失效）
// 生成的签名写进 csgo_feel.sig.ini，运行时用 hook::Pattern::Parse 扫描。
//
// 本模块是纯函数：不碰内存、不依赖 Windows，可离线断言。

#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

namespace feel::sig
{
struct Signature
{
    std::vector<uint8_t> bytes;  // 采样到的原始字节（打野位置保留原值，匹配时不看）
    std::vector<uint8_t> mask;   // 1 = 必须相等，0 = 任意

    int Length() const { return static_cast<int>(bytes.size()); }
    bool Empty() const { return bytes.empty(); }
    bool Valid() const { return !bytes.empty() && bytes.size() == mask.size(); }
    int FixedBytes() const;
    int Wildcards() const { return Length() - FixedBytes(); }
    float WildcardRatio() const;

    // "48 8B ?? 89" 形式；空签名返回空串。
    std::string Format() const;
    static bool Parse(const std::string& text, Signature& out);
};

// 从 code[0..avail) 采样 want 字节，并把「会随版本变化」的位置打野：
//   * E8/E9 rel32、EB rel8
//   * RIP 相对寻址的 disp32（modrm mod=00 rm=101）
//   * C7 /xx imm32、B8+rd imm32、push imm32
//   * 明显的 4 字节绝对地址（落在进程地址空间范围内）
bool Build(const uint8_t* code, size_t avail, int want, Signature& out);

bool MatchAt(const uint8_t* data, size_t size, size_t at, const Signature& signature);

// 在 data 里找所有命中位置（去重、按地址升序）。
int FindAll(const uint8_t* data, size_t size, const Signature& signature, std::vector<size_t>& hits,
            size_t maxHits = 64);

// 从 minLen 逐步加长到 maxLen，直到唯一命中。
// 返回 false 表示到 maxLen 仍不唯一（outMatches 给出最后的命中数）。
bool BuildUnique(const uint8_t* code, size_t avail, int minLen, int maxLen, Signature& out,
                 int& outMatches);
} // namespace feel::sig