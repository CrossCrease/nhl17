// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <string>
#include <discord_rpc.h>
#include "common/polyfill_thread.h"

namespace DiscordRPCHandler {

struct Activity;

class RPC {
    std::uint64_t startTimestamp;
    bool rpcEnabled = false;
    std::jthread worker;
    void publish(const std::string& game_name, const Activity& activity);

public:
    void init();
    void setStatusPlaying(const std::string& game_name);
    void shutdown();
    bool getRPCEnabled();
};

} // namespace DiscordRPCHandler
