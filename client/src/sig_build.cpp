#include "sig_build.h"

#include <cstdio>
#include <cstring>

namespace feel::sig
{
namespace
{
bool IsRex(uint8_t b) { return (b & 0xF0) == 0x40; }

void Wildcard(Signature& signature, int from, int count)
{
    for (int i = from; i < from + count && i < signature.Length(); ++i)
    {
        if (i >= 0) signature.mask[static_cast<size_t>(i)] = 0;
    }
}

// 极简 x86-64 长度解码：只为了知道「哪几个字节是 disp32 / imm32 / rel32」。
// 关键点：必须顺序解码，不能拿任意 4 字节窗口当地址去猜 —— 那样会把
// 指令本身（例如 48 8B C4 4C 89 ...）误当成地址整段打野，签名就废了。
// 解码失败就停下，后面保持「固定字节」，宁可少打野也不要错打野。
bool Decode(const uint8_t* p, int avail, int& len, int& fieldOffset, int& fieldLen)
{
    fieldOffset = -1;
    fieldLen = 0;
    int i = 0;
    while (i < avail)
    {
        const uint8_t b = p[i];
        if (b == 0x66 || b == 0x67 || b == 0xF2 || b == 0xF3 || b == 0xF0 || b == 0x2E || b == 0x3E ||
            b == 0x26 || b == 0x36 || b == 0x64 || b == 0x65)
        {
            ++i;
            continue;
        }
        break;
    }
    if (i >= avail) return false;

    bool rexW = false;
    if (IsRex(p[i]))
    {
        rexW = (p[i] & 0x08) != 0;
        ++i;
    }
    if (i >= avail) return false;

    const uint8_t op = p[i];
    const int opAt = i;

    // push/pop r64、nop、cdq、ret、int3：单字节
    if ((op >= 0x50 && op <= 0x5F) || op == 0x90 || op == 0x98 || op == 0x99 || op == 0xC3 || op == 0xCC ||
        op == 0xC9 || op == 0xCB)
    {
        len = opAt + 1;
        return true;
    }
    // call / jmp rel32
    if (op == 0xE8 || op == 0xE9)
    {
        if (opAt + 5 > avail) return false;
        len = opAt + 5;
        fieldOffset = opAt + 1;
        fieldLen = 4;
        return true;
    }
    // jmp/jcc rel8
    if (op == 0xEB || op == 0xE3 || (op >= 0x70 && op <= 0x7F))
    {
        if (opAt + 2 > avail) return false;
        len = opAt + 2;
        fieldOffset = opAt + 1;
        fieldLen = 1;
        return true;
    }
    // 0F xx
    if (op == 0x0F)
    {
        if (opAt + 2 > avail) return false;
        const uint8_t op2 = p[opAt + 1];
        if (op2 >= 0x80 && op2 <= 0x8F)
        {
            if (opAt + 6 > avail) return false;
            len = opAt + 6;
            fieldOffset = opAt + 2;
            fieldLen = 4;
            return true;
        }
        if (op2 == 0x1F || op2 == 0x1E || op2 == 0xB6 || op2 == 0xB7 || op2 == 0xBE || op2 == 0xBF ||
            op2 == 0x10 || op2 == 0x11 || op2 == 0x28 || op2 == 0x29 || op2 == 0x57 || op2 == 0x6F ||
            op2 == 0x7F || op2 == 0xEF || op2 == 0xAF || op2 == 0x45 || op2 == 0x44)
        {
            // 进入 modrm 分支
            i = opAt + 2;
            const uint8_t modrm = p[i];
            const int mod = (modrm >> 6) & 0x03;
            const int rm = modrm & 0x07;
            int size = i + 1;
            if (mod == 0x00 && rm == 0x05)
            {
                if (size + 4 > avail) return false;
                len = size + 4;
                fieldOffset = size;
                fieldLen = 4;
                return true;
            }
            if (mod != 0x03 && rm == 0x04) ++size;
            if (mod == 0x01) ++size;
            else if (mod == 0x02)
            {
                if (size + 4 > avail) return false;
                len = size + 4;
                fieldOffset = size;
                fieldLen = 4;
                return true;
            }
            if (mod == 0x00 && rm != 0x05 && rm != 0x04) { len = size; return true; }
            len = size;
            return true;
        }
        return false;
    }
    // mov r64, imm64 / mov r32, imm32
    if (op >= 0xB8 && op <= 0xBF)
    {
        const int immAt = opAt + 1;
        const int immLen = rexW ? 8 : 4;
        if (immAt + immLen > avail) return false;
        len = immAt + immLen;
        fieldOffset = immAt;
        fieldLen = immLen;
        return true;
    }
    // 带 modrm 的常见指令
    const bool hasModrm = op == 0x8D || op == 0x8B || op == 0x89 || op == 0x3B || op == 0x39 || op == 0x63 ||
                          op == 0x85 || op == 0x8A || op == 0x88 || op == 0x03 || op == 0x2B || op == 0x33 ||
                          op == 0x01 || op == 0x09 || op == 0x21 || op == 0x29 || op == 0x31 || op == 0x23 ||
                          op == 0x0B || op == 0x13 || op == 0x1B || op == 0x00 || op == 0x02 || op == 0x0A ||
                          op == 0xAF || op == 0x6B || op == 0xFE || op == 0xFF || op == 0xC6 || op == 0xC7 ||
                          op == 0x81 || op == 0x83 || op == 0xD1 || op == 0xD3 || op == 0xC1 || op == 0xF7;
    if (!hasModrm) return false;

    const int modrmAt = opAt + 1;
    if (modrmAt >= avail) return false;
    const uint8_t modrm = p[modrmAt];
    const int mod = (modrm >> 6) & 0x03;
    const int rm = modrm & 0x07;
    int size = modrmAt + 1;
    int dispAt = -1;
    int dispLen = 0;
    if (mod != 0x03 && rm == 0x04)
    {
        if (size >= avail) return false;
        ++size; // SIB
    }
    if (mod == 0x00 && rm == 0x05)
    {
        dispAt = size;
        dispLen = 4; // RIP 相对
    }
    else if (mod == 0x01)
    {
        dispAt = size;
        dispLen = 1;
    }
    else if (mod == 0x02)
    {
        dispAt = size;
        dispLen = 4;
    }
    if (dispLen)
    {
        if (dispAt + dispLen > avail) return false;
        size = dispAt + dispLen;
    }
    // 立即数
    int immLen = 0;
    if (op == 0x81) immLen = 4;
    else if (op == 0x83 || op == 0xC6) immLen = 1;
    else if (op == 0xC7) immLen = 4;
    else if (op == 0x6B) immLen = 1;
    else if (op == 0x69) immLen = 4;
    else if (op == 0xC1) immLen = 1;
    if (immLen)
    {
        if (size + immLen > avail) return false;
        size += immLen;
    }
    len = size;
    if (dispLen == 4)
    {
        fieldOffset = dispAt;
        fieldLen = 4;
    }
    else if (dispLen == 1)
    {
        // disp8 是结构体成员偏移，保留为固定字节（改版时更容易发现不匹配）
        fieldOffset = -1;
        fieldLen = 0;
    }
    return true;
}
} // namespace

int Signature::FixedBytes() const
{
    int fixed = 0;
    for (uint8_t flag : mask)
    {
        if (flag) ++fixed;
    }
    return fixed;
}

float Signature::WildcardRatio() const
{
    if (Empty()) return 0.0f;
    return static_cast<float>(Wildcards()) / static_cast<float>(Length());
}

std::string Signature::Format() const
{
    std::string text;
    text.reserve(bytes.size() * 3);
    char buffer[8];
    for (size_t i = 0; i < bytes.size(); ++i)
    {
        if (i) text.push_back(' ');
        if (mask.size() == bytes.size() && !mask[i])
        {
            text += "??";
            continue;
        }
        std::snprintf(buffer, sizeof(buffer), "%02X", bytes[i]);
        text += buffer;
    }
    return text;
}

bool Signature::Parse(const std::string& text, Signature& out)
{
    out.bytes.clear();
    out.mask.clear();
    size_t i = 0;
    while (i < text.size())
    {
        while (i < text.size() && (text[i] == ' ' || text[i] == '\t' || text[i] == '\n' || text[i] == '\r'))
        {
            ++i;
        }
        if (i >= text.size()) break;
        if (text[i] == '?' )
        {
            while (i < text.size() && text[i] == '?') ++i;
            out.bytes.push_back(0);
            out.mask.push_back(0);
            continue;
        }
        if (i + 1 >= text.size()) return false;
        int value = 0;
        for (int k = 0; k < 2; ++k)
        {
            const char c = text[i + static_cast<size_t>(k)];
            int digit = -1;
            if (c >= '0' && c <= '9') digit = c - '0';
            else if (c >= 'a' && c <= 'f') digit = c - 'a' + 10;
            else if (c >= 'A' && c <= 'F') digit = c - 'A' + 10;
            else return false;
            value = value * 16 + digit;
        }
        out.bytes.push_back(static_cast<uint8_t>(value));
        out.mask.push_back(1);
        i += 2;
    }
    return out.Valid();
}

bool Build(const uint8_t* code, size_t avail, int want, Signature& out)
{
    out.bytes.clear();
    out.mask.clear();
    if (!code || want <= 0) return false;
    const int length = static_cast<int>(avail < static_cast<size_t>(want) ? avail : static_cast<size_t>(want));
    if (length <= 0) return false;
    out.bytes.assign(code, code + length);
    out.mask.assign(static_cast<size_t>(length), 1);

    int i = 0;
    while (i < length)
    {
        int len = 0;
        int fieldOffset = -1;
        int fieldLen = 0;
        if (!Decode(code + i, length - i, len, fieldOffset, fieldLen) || len <= 0) break;
        if (fieldOffset >= 0)
        {
            const int room = length - (i + fieldOffset);
            Wildcard(out, i + fieldOffset, fieldLen < room ? fieldLen : room);
        }
        i += len;
    }
    return out.Valid();
}

bool MatchAt(const uint8_t* data, size_t size, size_t at, const Signature& signature)
{
    if (!data || !signature.Valid()) return false;
    const size_t length = signature.bytes.size();
    if (at + length > size) return false;
    for (size_t i = 0; i < length; ++i)
    {
        if (signature.mask[i] && data[at + i] != signature.bytes[i]) return false;
    }
    return true;
}

int FindAll(const uint8_t* data, size_t size, const Signature& signature, std::vector<size_t>& hits,
            size_t maxHits)
{
    hits.clear();
    if (!data || !signature.Valid() || size < signature.bytes.size()) return 0;
    const size_t length = signature.bytes.size();
    const size_t limit = size - length;
    int count = 0;
    for (size_t at = 0; at <= limit; ++at)
    {
        if (!MatchAt(data, size, at, signature)) continue;
        ++count;
        if (hits.size() < maxHits) hits.push_back(at);
    }
    return count;
}

bool BuildUnique(const uint8_t* code, size_t avail, int minLen, int maxLen, Signature& out,
                 int& outMatches)
{
    outMatches = 0;
    if (!code || minLen <= 0) return false;
    if (maxLen < minLen) maxLen = minLen;
    for (int want = minLen; want <= maxLen; want += 8)
    {
        Signature candidate;
        if (!Build(code, avail, want, candidate)) break;
        std::vector<size_t> hits;
        const int matches = FindAll(code, avail, candidate, hits, 8);
        outMatches = matches;
        if (matches == 1)
        {
            out = candidate;
            return true;
        }
    }
    return false;
}
} // namespace feel::sig
