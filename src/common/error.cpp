// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstddef>
#ifdef _WIN32
#include <windows.h>

#include <psapi.h>
#else
#include <cerrno>
#include <cstring>
#endif

#include <atomic>
#include <fmt/format.h>

#include "common/error.h"
#include "common/logging/log.h"
#include "common/types.h"

namespace Common {

std::string NativeErrorToString(int e) {
#ifdef _WIN32
    LPSTR err_str;

    DWORD res = FormatMessageA(FORMAT_MESSAGE_FROM_SYSTEM | FORMAT_MESSAGE_ALLOCATE_BUFFER |
                                   FORMAT_MESSAGE_IGNORE_INSERTS,
                               nullptr, e, MAKELANGID(LANG_ENGLISH, SUBLANG_ENGLISH_US),
                               reinterpret_cast<LPSTR>(&err_str), 1, nullptr);
    if (!res) {
        return "(FormatMessageA failed to format error)";
    }
    std::string ret(err_str);
    LocalFree(err_str);
    return ret;
#else
    char err_str[255];
#if defined(__GLIBC__) && (_GNU_SOURCE || (_POSIX_C_SOURCE < 200112L && _XOPEN_SOURCE < 600)) ||   \
    defined(ANDROID)
    // Thread safe (GNU-specific)
    const char* str = strerror_r(e, err_str, sizeof(err_str));
    return std::string(str);
#else
    // Thread safe (XSI-compliant)
    int second_err = strerror_r(e, err_str, sizeof(err_str));
    if (second_err != 0) {
        return "(strerror_r failed to format error)";
    }
    return std::string(err_str);
#endif // GLIBC etc.
#endif // _WIN32
}

std::string GetLastErrorMsg() {
#ifdef _WIN32
    return NativeErrorToString(GetLastError());
#else
    return NativeErrorToString(errno);
#endif
}

std::string DescribeHostMemory() {
#ifdef _WIN32
    MEMORYSTATUSEX memory{.dwLength = sizeof(memory)};
    if (!GlobalMemoryStatusEx(&memory)) {
        return "unavailable";
    }
    PROCESS_MEMORY_COUNTERS process{.cb = sizeof(process)};
    GetProcessMemoryInfo(GetCurrentProcess(), &process, sizeof(process));
    const auto gb = [](u64 bytes) { return static_cast<double>(bytes) / (1024.0 * 1024 * 1024); };
    return fmt::format("RAM {:.1f} of {:.1f} GB free, RAM plus page file {:.1f} of {:.1f} GB free, "
                       "{:.1f} GB used by the game",
                       gb(memory.ullAvailPhys), gb(memory.ullTotalPhys),
                       gb(memory.ullAvailPageFile), gb(memory.ullTotalPageFile),
                       gb(process.PagefileUsage));
#else
    return "unavailable";
#endif
}

void ReportOutOfMemory(std::string_view what) {
    static std::atomic_bool reported{};
    if (reported.exchange(true)) {
        return;
    }
    LOG_CRITICAL(Core, "Out of memory ({}): {}", what, DescribeHostMemory());
#ifdef _WIN32
    MEMORYSTATUSEX memory{.dwLength = sizeof(memory)};
    const bool windows_is_full =
        GlobalMemoryStatusEx(&memory) && memory.ullAvailPageFile < 1024ULL * 1024 * 1024;
    MessageBoxA(nullptr,
                windows_is_full
                    ? "NHL 17 has to close: Windows has no memory left (RAM plus page file).\n\n"
                      "- Close other programs before you play.\n"
                      "- Let Windows manage the page file size: Settings > System > About > "
                      "Advanced system settings > Performance Settings > Advanced > Virtual "
                      "memory > \"Automatically manage paging file size\"."
                    : "NHL 17 has to close: the graphics driver has no memory left for it.\n\n"
                      "Close other games and programs that use the graphics card. A lower "
                      "resolution in the launcher's Game options needs less memory.",
                "CrossCrease NHL 17", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#endif
}

} // namespace Common
