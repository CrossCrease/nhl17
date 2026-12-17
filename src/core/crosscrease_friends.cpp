// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_friends.h"

#include <chrono>
#include <condition_variable>
#include <map>
#include <mutex>
#include <thread>

#include "common/singleton.h"
#include "core/libraries/pad/pad.h"
#include "input/controller.h"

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
Reply Post(const Json& request) {
    const u64 id =
        Libraries::Np::NpHandler::GetInstance().SubmitCrossCreaseFriends(request.dump());
    if (id == 0) {
        return {0, Json::object()}; // not signed in to the NHL 17 server (yet)
    }
    std::unique_lock lock(g_mutex);
    if (!g_replied.wait_for(lock, REPLY_TIMEOUT, [id] { return g_replies.contains(id); })) {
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

void Start() {
    CrossCrease::FriendsPanel::Host host;
    host.game = "nhl17";
    host.modes = {{"versus", "Ranked Quick Match"}};
    host.custom_invite = {"custom", "Custom Match",
                          "Custom Matchmaking > Unranked. Set your rules and search."};
    host.custom_prompt = "Highlight Ranked Quick Match in Online Versus first. Accept starts a private, unranked search with the host's rules.";
    host.custom_guest = "Host sets the rules. If search hasn't started, select Ranked Quick Match while the invite is active.";
    host.start_custom_search = [] {
        auto* pad = (*Common::Singleton<Input::GameControllers>::Instance())[0];
        constexpr auto cross = Libraries::Pad::OrbisPadButtonDataOffset::Cross;
        pad->Button(cross, true);
        std::this_thread::sleep_for(std::chrono::milliseconds(130));
        pad->Button(cross, false);
    };
    host.post = Post;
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
