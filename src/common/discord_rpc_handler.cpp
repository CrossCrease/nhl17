// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <cstring>
#include <ctime>
#include "discord_rpc_handler.h"

namespace DiscordRPCHandler {

void RPC::init() {
    DiscordEventHandlers handlers{};

    Discord_Initialize("1583035147865825344", &handlers, 0, nullptr);
    startTimestamp = time(nullptr);
    rpcEnabled = true;
}

void RPC::setStatusPlaying(const std::string& game_name) {
    DiscordRichPresence rpc{};
    rpc.details = "Plays on CrossCrease";
    rpc.largeImageKey = "cover";
    rpc.largeImageText = game_name.c_str();
    rpc.smallImageKey = "https://crosscrease.com/assets/apple-touch-icon.png";
    rpc.smallImageText = "CrossCrease";
    rpc.startTimestamp = startTimestamp;
    Discord_UpdatePresence(&rpc);
}

void RPC::shutdown() {
    if (rpcEnabled) {
        rpcEnabled = false;
        Discord_ClearPresence();
        Discord_Shutdown();
    }
}

bool RPC::getRPCEnabled() {
    return rpcEnabled;
}

} // namespace DiscordRPCHandler
