// SPDX-FileCopyrightText: 2013 Dolphin Emulator Project
// SPDX-FileCopyrightText: 2014 Citra Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>

namespace Common {

// Generic function to get last error message.
// Call directly after the command or use the error num.
// This function might change the error code.
// Defined in error.cpp.
[[nodiscard]] std::string GetLastErrorMsg();

// Like GetLastErrorMsg(), but passing an explicit error code.
// Defined in error.cpp.
[[nodiscard]] std::string NativeErrorToString(int e);

// How much memory Windows has left, for the log. The commit limit is RAM plus page file: programs
// (and graphics drivers) are refused memory at that limit, even with RAM and VRAM free.
[[nodiscard]] std::string DescribeHostMemory();

// Logs the memory left and tells the player, once, that the game cannot go on without more.
void ReportOutOfMemory(std::string_view what);

} // namespace Common
