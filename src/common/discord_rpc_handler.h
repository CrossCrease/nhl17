// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <cstdint>
#include <string>
#include <discord_rpc.h>

namespace DiscordRPCHandler {

class RPC {
    std::uint64_t startTimestamp;
    bool rpcEnabled = false;

public:
    void init();
    void setStatusPlaying(const std::string& game_name);
    void shutdown();
    bool getRPCEnabled();
};

} // namespace DiscordRPCHandler
