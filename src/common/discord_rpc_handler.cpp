// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <chrono>
#include <nlohmann/json.hpp>
#include "common/discord_activity.h"
#include "core/crosscrease_friends.h"
#include "core/emulator_settings.h"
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
    const bool names = EmulatorSettings.IsDiscordOpponents();
    const bool network = EmulatorSettings.IsShadNetEnabled() && EmulatorSettings.IsConnectedToNetwork();
    publish(game_name, {});
    worker = std::jthread([this, game_name, names, network](std::stop_token stop) {
        Activity previous;
        while (Common::StoppableTimedWait(stop, std::chrono::seconds(4))) {
            const auto response = network ? CrossCreaseFriends::DiscordActivity(names) : "";
            const auto activity = Describe(response, CrossCreaseLive::CurrentScore(), network, names);
            if (!stop.stop_requested() && previous != activity) {
                publish(game_name, activity);
                previous = activity;
            }
        }
    });
}

void RPC::publish(const std::string& game_name, const Activity& activity) {
    DiscordRichPresence rpc{};
    rpc.state = activity.state.empty() ? nullptr : activity.state.c_str();
    rpc.details = activity.details.c_str();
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
        worker.request_stop();
        if (worker.joinable()) {
            worker.join();
        }
        Discord_ClearPresence();
        Discord_Shutdown();
    }
}

bool RPC::getRPCEnabled() {
    return rpcEnabled;
}

} // namespace DiscordRPCHandler
