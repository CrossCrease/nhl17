// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <string>
#include <string_view>
#include <vector>

#include "common/types.h"

// CrossCrease live rink: while an NHL 17 match runs, reads the puck, the players, the game clock,
// goals and the team stats from the game's memory and reports them to the CrossCrease server over
// the player's signed-in shadNet connection, so crosscrease.com can show the match as it happens.
// The server only accepts reports from players in a running online game; offline matches are
// read but never shown.
namespace CrossCreaseLive {

struct Scoreboard {
    int period = -1;
    int home = -1;
    int away = -1;
    std::string home_code;
    std::string away_code;
};

Scoreboard CurrentScore();
void MatchFileChanged(std::string_view path, bool opened);
bool MatchPresentationActive();
bool CopyGuestData(const void* data, char* destination, u64 size);

// Called once the game's main executable is loaded. Does nothing for other games or for an
// NHL 17 version whose memory layout is not known.
void Start(u64 eboot_base);

// The server's answer to a live report (shadNet reply body after the error byte).
void OnReply(u8 error, const std::vector<u8>& body);

} // namespace CrossCreaseLive
