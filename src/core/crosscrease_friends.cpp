// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_friends.h"

#include <algorithm>
#include <atomic>
#include <charconv>
#include <chrono>
#include <cmath>
#include <imgui.h>
#include <condition_variable>
#include <map>
#include <mutex>
#include <optional>
#include <thread>

#include "common/singleton.h"
#include "core/libraries/pad/pad.h"
#include "input/controller.h"

#include <crosscrease/friends_panel.h>
#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "core/libraries/np/np_handler/np_handler.h"
#include "core/net/direct_path.h"
#include "input/input_handler.h"
#include "input/input_mouse.h"

namespace CrossCreaseFriends {
namespace {

using Json = nlohmann::json;
using Reply = CrossCrease::FriendsPanel::Reply;

enum class Victory { None, Ranked, Unranked, ShootoutRanked, ShootoutUnranked, HutCompetitive, HutSeason, HutPlayoffs, HutDraft };
std::atomic<Victory> pending_victory{Victory::None};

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

using Button = Libraries::Pad::OrbisPadButtonDataOffset;
using namespace std::chrono_literals;
std::atomic_bool at_home{false};

bool Tap(Button button) {
    auto* pad = (*Common::Singleton<Input::GameControllers>::Instance())[0];
    if (static_cast<u32>(pad->ReadState().buttonsState) != 0) {
        return false;
    }
    pad->Button(button, true);
    std::this_thread::sleep_for(130ms);
    pad->Button(button, false);
    std::this_thread::sleep_for(250ms);
    return true;
}

Reply PanelRequest(const Json& request) {
    const bool home = at_home.load() && request.value("op", "") == "challenge_respond" &&
                      request.value("accept", false);
    if (request.value("op", "") == "state") {
        // Older servers refuse the extra key.
        auto state = request;
        state["privateOtp"] = true;
        auto reply = Post(state);
        if (reply.status != 400) {
            return reply;
        }
    }
    auto reply = Post(request);
    if (!home || reply.status != 200 || reply.body.value("mode", "") != "custom") {
        return reply;
    }
    // A previous visit may still be cached by the server. Never search from Home.
    reply.body.erase("reservedCustom");
    const auto id = request.value("id", "");
    if (id.empty() || reply.body.value("id", "") != id ||
        !reply.body.contains("customAcceptedAt") || !reply.body["customAcceptedAt"].is_number_unsigned()) {
        return reply;
    }
    // Three previous bookmarks reach Home from the last section (same menu in 01.00 and 01.08).
    // Right focuses Play Now from any Home row, then Down selects Online Versus.
    for (auto button : {Button::L1, Button::L1, Button::L1, Button::Right, Button::Down, Button::Cross}) {
        if (!at_home.load() || !Tap(button)) {
            return reply;
        }
    }
    const auto ready = Post({{"op", "custom_ready"}, {"id", id},
                             {"since", reply.body["customAcceptedAt"]}});
    if (ready.status == 200 && ready.body.value("reservedCustom", "") == id && !at_home.load()) {
        reply.body["reservedCustom"] = id;
    }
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

void ObserveResource(std::string_view path) {
    constexpr std::string_view prefix = "/app0/nhl/ui/features/";
    if (!path.starts_with(prefix) || !path.ends_with(".lreq")) {
        return;
    }
    path.remove_prefix(prefix.size());
    if (path == "homepage/vvms/matchupprovider.lreq") {
        at_home.store(true);
    } else if (!path.starts_with("homepage/")) {
        at_home.store(false);
    }
}

std::string DiscordActivity(bool names) {
    auto reply = Post({{"op", "discord_activity"}, {"names", names}}, std::chrono::seconds(2));
    return reply.status == 200 ? reply.body.dump() : std::string{};
}

template <size_t N>
static bool ReadHex(const Json& value, std::array<u8, N>& out) {
    if (!value.is_string() || value.get_ref<const std::string&>().size() != 2 * N) {
        return false;
    }
    const auto& text = value.get_ref<const std::string&>();
    for (size_t i = 0; i < N; ++i) {
        const char* end = text.data() + 2 * i + 2;
        if (std::from_chars(end - 2, end, out[i], 16).ptr != end) {
            return false;
        }
    }
    return true;
}

// The server's answers for the direct path. Anything unexpected means: stay on the relay.
static Core::Net::Direct::Server DirectServer() {
    using namespace Core::Net;
    using namespace std::chrono_literals;
    Direct::Server server;
    server.start = []() -> std::optional<Direct::Offer> {
        const auto reply = Post({{"op", "direct_start"}}, 5s);
        const Json& b = reply.body;
        Direct::Offer offer;
        const auto number = [&](const char* name, u64 most) -> std::optional<u64> {
            const auto it = b.find(name);
            if (it == b.end() || !it->is_number_unsigned() || it->get<u64>() > most) {
                return std::nullopt;
            }
            return it->get<u64>();
        };
        const auto slot = number("slot", 1);
        const auto samples = number("samples", 100);
        if (reply.status != 200 || !slot || !samples ||
            !ReadHex(b.value("id", Json{}), offer.id) ||
            !ReadHex(b.value("key", Json{}), offer.key)) {
            return std::nullopt;
        }
        offer.slot = static_cast<u8>(*slot);
        offer.probe = {}; // the server learns the endpoints from its relays
        offer.samples = static_cast<size_t>(*samples);
        return offer;
    };
    server.peer = []() -> std::optional<Direct::Endpoint> {
        const auto reply = Post({{"op", "direct_peer"}}, 5s);
        if (reply.status != 200) {
            return std::nullopt;
        }
        const auto ip = reply.body.find("ip");
        const auto port = reply.body.find("port");
        if (ip == reply.body.end() || port == reply.body.end()) {
            return Direct::Endpoint{}; // the other player is not ready yet
        }
        if (!ip->is_number_unsigned() || !port->is_number_unsigned() || ip->get<u64>() == 0 ||
            ip->get<u64>() > 0xffffffff || port->get<u64>() < 1024 || port->get<u64>() > 65535) {
            return std::nullopt;
        }
        return Direct::Endpoint{ip->get<u32>(), port->get<u16>()};
    };
    server.report = [](const std::vector<int>& direct, const std::vector<int>& relay) {
        for (int i = 0; i < 6; ++i) {
            const auto reply = Post({{"op", "direct_report"}, {"samples", direct}, {"relay", relay}}, 5s);
            if (reply.status != 200) {
                return false;
            }
            if (const auto route = reply.body.find("route"); route != reply.body.end()) {
                return *route == "direct";
            }
        }
        return false;
    };
    server.lost = [] { Post({{"op", "direct_lost"}}, 5s); };
    // A warning, so that it is in the log with the default filter: one or two lines per match.
    server.log = [](const std::string& line) { LOG_WARNING(Lib_Net, "{}", line); };
    return server;
}

void Start() {
    // Lives as long as the program: the game's sockets use it.
    Core::Net::Direct::g_path = new Core::Net::Direct::Path(DirectServer());
    CrossCrease::FriendsPanel::Host host;
    host.game = "nhl17";
    host.modes = {{"versus", "Ranked Quick Match"}};
    host.custom_invite = {"custom", "Custom Match",
                          "Custom Matchmaking > Unranked. Set your rules and search."};
    host.custom_prompt = "Accept from the main menu or Online Versus hub. The host sets the rules for this unranked match.";
    host.custom_guest = "Joining your host. Leave the controls idle during the search.";
    host.start_custom_search = [] {
        // The hub stops at its left edge. Stats Central is two moves away.
        for (auto button : {Button::Left, Button::Left, Button::Cross}) {
            if (at_home.load() || !Tap(button)) {
                return;
            }
        }
    };
    host.team_invites = {
        {"otp", "Online Team Play", "Unranked invite. Open Online Team Play > Ranked OTP Quick Match."},
        {"dropin", "EASHL Drop-In", "Unranked invite. EASHL > Play Drop-In > Solo Quick Match."},
        {"otp2", "Online Team Play 2v2", "4/4 ready. Ranked OTP Quick Match is unranked here. Pick sides together."},
        {"dropin2", "EASHL Drop-In 2v2", "4/4 ready. Unranked. EASHL > Play Drop-In > Solo Quick Match. One goalie per side."}};
    host.post = PanelRequest;
    host.capture_changed = CaptureChanged;
    host.log = [](const std::string& line) { LOG_INFO(Lib_NpManager, "{}", line); };
    CrossCrease::FriendsPanel::Start(std::move(host));
}

void OnForfeitWin(std::string_view result) {
    if (result == "ranked") {
        pending_victory.store(Victory::Ranked);
    } else if (result == "unranked") {
        pending_victory.store(Victory::Unranked);
    } else if (result == "shootout.ranked") {
        pending_victory.store(Victory::ShootoutRanked);
    } else if (result == "shootout.unranked") {
        pending_victory.store(Victory::ShootoutUnranked);
    } else if (result == "hut-competitive") {
        pending_victory.store(Victory::HutCompetitive);
    } else if (result == "hut-season") {
        pending_victory.store(Victory::HutSeason);
    } else if (result == "hut-playoffs") {
        pending_victory.store(Victory::HutPlayoffs);
    } else if (result == "hut-draft") {
        pending_victory.store(Victory::HutDraft);
    }
}

void DrawForfeitWin(float width, float height) {
    using Button = Libraries::Pad::OrbisPadButtonDataOffset;
    static Victory victory = Victory::None;
    static double received = 0;
    static bool held = false;
    const auto now = ImGui::GetTime();
    if (const auto next = pending_victory.exchange(Victory::None); next != Victory::None) {
        victory = next;
        received = now;
        held = true;
    }
    if (victory == Victory::None) {
        return;
    }
    const auto state = (*Common::Singleton<Input::GameControllers>::Instance())[0]->ReadState();
    const bool confirm = True(state.buttonsState & (Button::Cross | Button::Circle));
    // The underlying game still owns the single OK action. Never inject an acknowledgment.
    if ((confirm && !held && now - received > 0.6) || now - received > 90) {
        victory = Victory::None;
        return;
    }
    held = confirm;
    auto* draw = ImGui::GetForegroundDrawList();
    const float unit = std::min(width / 1280.f, height / 720.f);
    const auto px = [unit](float size) { return std::round(size * unit); };
    const float x = std::round(width / 2) - px(530);
    const float y = std::round(height * 0.55f);
    const auto text = [&](float offset, float size, ImU32 color, const char* line) {
        draw->AddText(ImGui::GetFont(), px(size), {x, y + px(offset)}, color, line);
    };
    constexpr auto ice = IM_COL32(105, 212, 255, 255);
    draw->AddRectFilled({0, 0}, {width, y}, IM_COL32(6, 14, 23, 155));
    draw->AddRectFilled({0, y}, {width, height}, IM_COL32(17, 26, 36, 255));
    draw->AddRectFilled({x, y}, {x + px(66), y + px(4)}, ice);
    const bool shootout =
        victory == Victory::ShootoutRanked || victory == Victory::ShootoutUnranked;
    const bool unranked = victory == Victory::Unranked || victory == Victory::ShootoutUnranked;
    text(32, 17, ice,
         victory == Victory::HutCompetitive ? "HUT COMPETITIVE SEASONS   /   FINAL"
         : victory == Victory::HutSeason    ? "HUT ONLINE SEASONS   /   FINAL"
         : victory == Victory::HutPlayoffs  ? "HUT PLAYOFFS   /   FINAL"
         : victory == Victory::HutDraft     ? "DRAFT CHAMPIONS   /   FINAL"
         : shootout                         ? "ONLINE SHOOTOUT   /   FINAL"
                                            : "ONLINE VERSUS   /   FINAL");
    text(66, 38, IM_COL32_WHITE, "You won by forfeit");
    text(130, 23, IM_COL32_WHITE, "Your opponent quit. The result is recorded as a 1-0 win.");
    text(168, 19, IM_COL32(188, 203, 218, 255),
         victory == Victory::HutCompetitive ? "You get the Round Points for a win."
         : victory == Victory::HutSeason    ? "The win counts in your season."
         : victory == Victory::HutPlayoffs  ? "The win counts in your playoffs."
         : victory == Victory::HutDraft     ? "The win counts in your draft."
         : unranked ? "Unranked match. Your ranked record is unchanged."
                    : "The win counts toward your ranked record.");
    text(244, 19, ice, "X   Continue");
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
