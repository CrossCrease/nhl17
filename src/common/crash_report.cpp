// SPDX-FileCopyrightText: Copyright 2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <chrono>
#include <fstream>
#include <fmt/chrono.h>
#include <fmt/format.h>
#include "common/crash_report.h"
#include "common/elf_info.h"
#include "common/path_util.h"
#include "common/scm_rev.h"

namespace Common {

static std::atomic<VAddr> game_base{};

void SetCrashReportGameBase(VAddr base) {
    game_base.store(base, std::memory_order_release);
}

void WriteCrashReport(std::string_view kind, std::string_view code, std::string_view where) {
    static std::atomic_flag written;
    if (written.test_and_set()) {
        return;
    }
    try {
        const auto now = std::chrono::floor<std::chrono::seconds>(std::chrono::system_clock::now());
        std::ofstream file(FS::GetUserPath(FS::PathType::LogDir) / "crash.txt",
                           std::ios::binary | std::ios::trunc);
        file << fmt::format("format=1\nkind={}\ncode={}\naddress={}\ntime={:%Y-%m-%dT%H:%M:%SZ}\n"
                            "version={} {}\nlog={}\n",
                            kind, code, where, now, g_version, g_scm_desc, FS::LOG_FILE);
        if (const auto base = game_base.load(std::memory_order_acquire)) {
            const auto version = ElfInfo::Instance().AppVer();
            if (!version.empty() && version.size() <= 16 &&
                version.find_first_not_of("0123456789.") == std::string_view::npos) {
                file << fmt::format("game_version={}\n", version);
            }
            file << fmt::format("game_base={:#x}\n", base);
        }
    } catch (...) {
    }
}

} // namespace Common
