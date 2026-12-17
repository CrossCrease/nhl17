// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_friends.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>

#include <crosscrease/friends_panel.h>
#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "core/libraries/np/np_handler/np_handler.h"
#include "input/input_handler.h"
#include "input/input_mouse.h"

namespace CrossCreaseFriends {
namespace {

using Json = nlohmann::json;
using Reply = CrossCrease::FriendsPanel::Reply;

constexpr auto REPLY_TIMEOUT = std::chrono::seconds(10);

std::mutex g_mutex;
std::condition_variable g_replied;
std::map<u64, Reply> g_replies; // packet id -> reply, until its request picks it up

// One request through the NHL 17 server; waits for its reply (the panel's own thread).
Reply Post(const Json& request, std::chrono::milliseconds timeout = REPLY_TIMEOUT) {
    const u64 id =
        Libraries::Np::NpHandler::GetInstance().SubmitCrossCreaseFriends(request.dump());
    if (id == 0) {
        return {0, Json::object()}; // not signed in to the NHL 17 server (yet)
    }
    std::unique_lock lock(g_mutex);
    if (!g_replied.wait_for(lock, timeout, [id] { return g_replies.contains(id); })) {
        return {0, Json::object()};
    }
    Reply reply = std::move(g_replies[id]);
    g_replies.erase(id);
    return reply;
}

Input::MouseMode g_mouse_mode_before = Input::MouseMode::Off;

// The panel has the mouse and keyboard while it is open: the game must not keep keys held when it
// opened, and mouse-to-stick style input pauses until it closes.
void CaptureChanged(bool open) {
    if (open) {
        Input::ReleaseKeyboardAndMouse();
        g_mouse_mode_before = Input::GetMouseMode();
        if (g_mouse_mode_before != Input::MouseMode::Off) {
            Input::ToggleMouseModeTo(g_mouse_mode_before); // toggling the active mode turns it off
        }
    } else if (g_mouse_mode_before != Input::MouseMode::Off) {
        if (Input::GetMouseMode() == Input::MouseMode::Off) {
            Input::ToggleMouseModeTo(g_mouse_mode_before);
        }
        g_mouse_mode_before = Input::MouseMode::Off;
    }
}

} // namespace

std::string DiscordActivity(bool names) {
    auto reply = Post({{"op", "discord_activity"}, {"names", names}}, std::chrono::seconds(2));
    return reply.status == 200 ? reply.body.dump() : std::string{};
}

void Start() {
    CrossCrease::FriendsPanel::Host host;
    host.game = "nhl17";
    host.modes = {{"versus", "Online Versus"}}; // NHL 17 has one Online Versus mode
    host.team_invites = {
        {"otp", "Online Team Play", "Unranked invite. Open Online Team Play > Ranked OTP Quick Match."},
        {"dropin", "EASHL Drop-In", "Unranked invite. EASHL > Play Drop-In > Solo Quick Match."},
        {"otp2", "Online Team Play 2v2", "4/4 ready. Ranked OTP Quick Match is unranked here. Pick sides together."},
        {"dropin2", "EASHL Drop-In 2v2", "4/4 ready. Unranked. EASHL > Play Drop-In > Solo Quick Match. One goalie per side."}};
    host.post = [](const Json& request) {
        if (request.value("op", "") == "state") {
            auto state = request;
            state["privateOtp"] = true;
            auto reply = Post(state);
            if (reply.status != 400) {
                return reply;
            }
        }
        return Post(request);
    };
    host.capture_changed = CaptureChanged;
    host.log = [](const std::string& line) { LOG_INFO(Lib_NpManager, "{}", line); };
    CrossCrease::FriendsPanel::Start(std::move(host));
}

void OnReply(u64 pkt_id, u8 error, const std::vector<u8>& body) {
    // The server answers {"status": <HTTP-like status>, "value": <reply>} (the shadNet client
    // already took off the error byte in front).
    Reply reply{0, Json::object()};
    if (error == 0 && !body.empty()) {
        const Json value = Json::parse(body.begin(), body.end(), nullptr, false);
        if (value.is_object() && value.contains("status") && value["status"].is_number_integer()) {
            reply.status = value["status"].get<int>();
            if (value.contains("value") && value["value"].is_object()) {
                reply.body = value["value"];
            }
        }
    }
    {
        std::lock_guard lock(g_mutex);
        if (g_replies.size() > 64) {
            g_replies.clear(); // replies whose requests timed out
        }
        g_replies[pkt_id] = std::move(reply);
    }
    g_replied.notify_all();
}

} // namespace CrossCreaseFriends
