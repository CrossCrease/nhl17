// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <algorithm>
#include <array>
#include <atomic>
#include <string>
#include <string_view>
#include <nlohmann/json.hpp>

#include "core/crosscrease_live.h"

namespace DiscordRPCHandler {

struct Screen {
    std::string_view status;
    const char* label;
};

inline constexpr Screen Screens[] = {
    {"Main Menu", "Main Menu"},
    {"In the Main Menu", "Main Menu"},
    {"Play Now", "Play Now"},
    {"Franchise Mode", "Franchise Mode"},
    {"Be A Pro", "Be A Pro"},
    {"Practice", "Practice"},
    {"EASHL", "EASHL"},
    {"Online Versus", "Online Versus"},
    {"Hockey Ultimate Team", "Hockey Ultimate Team"},
};

inline std::atomic<const char*> screen{nullptr};

// Only publish known labels. Never forward a raw platform message or player-authored text.
inline void ObserveStatus(std::string_view value) {
    for (const auto& entry : Screens) {
        if (value == entry.status) {
            screen.store(entry.label);
            return;
        }
    }
    screen.store(nullptr);
}

struct Activity {
    std::string details = "Plays on CrossCrease";
    std::string state;

    bool operator==(const Activity&) const = default;
};

inline Activity Describe(const std::string& response, CrossCreaseLive::Scoreboard score,
                            bool network, bool names) {
    const auto json = nlohmann::json::parse(response, nullptr, false);
    auto field = [&](const char* key) -> std::string {
        if (json.is_object() && json.contains(key) && json[key].is_string()) {
            return json[key].get<std::string>();
        }
        return {};
    };
    const auto phase = field("phase");
    const auto mode = field("mode");
    static constexpr std::string_view modes[] = {
        "Online game",          "Online Versus",      "Online Team Play",
        "EASHL Drop-In",        "EASHL Club Seasons", "EASHL Club Playoffs",
        "EASHL Challenge Club", "HUT Online Seasons", "HUT Play a Friend"};
    const bool online = std::find(std::begin(modes), std::end(modes), mode) != std::end(modes);
    const bool playing = score.period >= 0 && score.period <= 9;
    const char* location = screen.load();
    std::string state;
    if (online && phase == "searching") {
        return {.state = mode + " · Searching"};
    }
    if (online && phase == "lobby") {
        return {.state = mode + " · Lobby"};
    }
    if (online && phase == "match") {
        state = mode;
        const auto rival = field("opponent");
        if (names && mode.starts_with("Online Versus") && rival.size() >= 3 && rival.size() <= 16 &&
            rival.find_first_not_of(
                "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-") ==
                std::string::npos) {
            state += " · vs " + rival;
        }
    } else if (playing) {
        state = !network || phase == "idle" ? "Offline" : "In game";
        if (location &&
            (std::string_view(location) == "Play Now" || std::string_view(location) == "Be A Pro" ||
             std::string_view(location) == "Franchise Mode")) {
            state += std::string(" · ") + location;
        }
    } else {
        return {.state = location ? location : ""};
    }
    Activity activity{.details = state};
    if (playing) {
        if (score.home >= 0 && score.away >= 0 && score.home <= 99 && score.away <= 99) {
            const bool known = !score.home_code.empty() && !score.away_code.empty();
            activity.state += known ? score.home_code : "Home";
            activity.state += " " + std::to_string(score.home) + "–" + std::to_string(score.away) + " ";
            activity.state += known ? score.away_code : "Away";
        }
        static constexpr const char* periods[] = {"1st", "2nd", "3rd", "OT"};
        if (!activity.state.empty()) {
            activity.state += " · ";
        }
        activity.state += score.period < 4 ? periods[score.period] : "OT" + std::to_string(score.period - 2);
    }
    return activity;
}

} // namespace DiscordRPCHandler
