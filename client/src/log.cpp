#include "log.h"

#include <cstdarg>
#include <cstring>
#include <cstdio>
#include <share.h>
#include <mutex>
#include <string>

namespace feel
{
namespace {
std::mutex g_mutex;
FILE* g_file = nullptr;
size_t g_written = 0;   // 当前日志字节数，用于轮转判断
HMODULE g_module = nullptr;  // 记下 DLL 句柄，轮转时才能找回同一个路径
constexpr size_t kMaxBytes = 2 * 1024 * 1024;  // 2MB 后轮转，避免日志无限膨胀
}

std::wstring ModuleDirectory(HMODULE module)
{
    wchar_t path[MAX_PATH]{};
    if (!GetModuleFileNameW(module, path, MAX_PATH))
        return L".";

    std::wstring full(path);
    size_t slash = full.find_last_of(L"\\/");
    return slash == std::wstring::npos ? L"." : full.substr(0, slash);
}

// 日志文件名固定带 pid（多开 cs2 / 已注入旧版时不会互相抢独占句柄）。
std::wstring LogPathFor(HMODULE module)
{
    wchar_t name[64]{};
    swprintf_s(name, L"\\csgo_feel_client_%lu.log", GetCurrentProcessId());
    return ModuleDirectory(module) + name;
}

void LogInit(HMODULE module)
{
    std::wstring file = LogPathFor(module);

    std::lock_guard lock(g_mutex);
    if (g_file) return;
    g_module = module;
    // 显式 _SH_DENYNO：注入进程里写日志时，外部（PowerShell/记事本）仍能读
    g_file = _wfsopen(file.c_str(), L"ab", _SH_DENYNO);

    // 续写时把已有长度记下来，轮转判断才准确
    if (g_file)
    {
        const long long size = _ftelli64(g_file);
        g_written = size > 0 ? static_cast<size_t>(size) : 0;
    }
}

void Log(const char* fmt, ...)
{
    char buffer[2048];
    va_list args;
    va_start(args, fmt);
    vsnprintf_s(buffer, sizeof(buffer), _TRUNCATE, fmt, args);
    va_end(args);

    OutputDebugStringA("[csgo-feel] ");
    OutputDebugStringA(buffer);
    OutputDebugStringA("\n");

    std::lock_guard lock(g_mutex);
    if (!g_file) return;

    SYSTEMTIME st;
    GetLocalTime(&st);
    char line[2048 + 16];
    int n = _snprintf_s(line, sizeof(line), _TRUNCATE,
                        "[%02d:%02d:%02d] %s\n", st.wHour, st.wMinute, st.wSecond, buffer);
    // _TRUNCATE 截断时返回 -1，但缓冲区仍然是 NUL 结尾的。
    // 原来直接 return 会把整条日志吞掉（长行等于永久丢失），这里按实际长度写入。
    if (n < 0)
    {
        n = static_cast<int>(sizeof(line) - 1);
    }

    // 轮转：超过 2MB 就把旧文件挪到 .1，重新开一个空的。
    // 原来没有上限，日志会一直涨到把磁盘塞满。
    if (g_written + static_cast<size_t>(n) > kMaxBytes)
    {
        std::wstring path = LogPathFor(g_module);
        fclose(g_file);
        g_file = nullptr;
        g_written = 0;
        std::wstring rotated = path + L".1";
        MoveFileExW(path.c_str(), rotated.c_str(), MOVEFILE_REPLACE_EXISTING);
        g_file = _wfsopen(path.c_str(), L"ab", _SH_DENYNO);
        if (!g_file) return;
    }

    fwrite(line, 1, static_cast<size_t>(n), g_file);
    g_written += static_cast<size_t>(n);
    fflush(g_file);
}
}
