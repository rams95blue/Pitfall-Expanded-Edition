#include "log.h"

#include <cstdarg>
#include <cstdio>
#include <windows.h>

namespace ptlelog {
namespace {
FILE* g_file = nullptr;
CRITICAL_SECTION g_lock;
bool g_init = false;
}  // namespace

void Open(const char* path) {
    if (!g_init) {
        InitializeCriticalSection(&g_lock);
        g_init = true;
    }
    g_file = std::fopen(path, "w");
}

void Write(const char* fmt, ...) {
    if (!g_file) return;
    EnterCriticalSection(&g_lock);
    SYSTEMTIME t;
    GetLocalTime(&t);
    std::fprintf(g_file, "[%02d:%02d:%02d.%03d] ", t.wHour, t.wMinute, t.wSecond, t.wMilliseconds);
    va_list ap;
    va_start(ap, fmt);
    std::vfprintf(g_file, fmt, ap);
    va_end(ap);
    std::fputc('\n', g_file);
    std::fflush(g_file);
    LeaveCriticalSection(&g_lock);
}

}  // namespace ptlelog
