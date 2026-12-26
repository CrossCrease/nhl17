// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>

#include "common/types.h"

namespace CrossCreaseTuner {

void Start(u64 base, std::string_view title, std::string_view version);
std::string Receive(const void* connection, std::string_view message);
void Disconnect(const void* connection);

} // namespace CrossCreaseTuner
