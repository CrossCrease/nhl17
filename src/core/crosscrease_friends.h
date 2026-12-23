// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

// NHL 17's part of the CrossCrease friends panel (externals/friends-panel, the same panel in every
// CrossCrease game). The panel's requests go to the NHL 17 CrossCrease server over the player's
// signed-in shadNet connection (command CrossCreaseFriends), which passes them on to the
// CrossCrease ID service.

#pragma once

#include <string_view>
#include <string>
#include <vector>

#include "common/types.h"

namespace CrossCreaseFriends {

std::string DiscordActivity(bool names);

// Starts the panel (once).
void Start();
void ObserveResource(std::string_view path);
// "ranked" or "unranked" (Online Versus), "shootout.ranked" or "shootout.unranked".
void OnForfeitWin(std::string_view result);
void DrawForfeitWin(float width, float height);

// A reply to a CrossCreaseFriends request (network thread).
void OnReply(u64 pkt_id, u8 error, const std::vector<u8>& body);

} // namespace CrossCreaseFriends
