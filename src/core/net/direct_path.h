// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <functional>
#include <mutex>
#include <optional>
#include <span>
#include <thread>
#include <vector>
#include "common/types.h"

// A direct connection for one-on-one games when it has lower latency than the relay.
//
// The game always sends to its relay address. While a new game loads, this measures the direct UDP
// path and the relay path to the other player at the same time, from the game's own socket, with
// signed packets and a one-time secret from the server. When the server answers that the direct path is better, the game's packets go
// straight to the other player, and packets from there reach the game with the relay's address, so
// the game does not notice. The relay stays open: a direct path that stops goes back to it.
//
// Same protocol as in NHL 20 (nhl20 src/core/net/direct_path.h), where it was written first.
namespace Core::Net::Direct {

struct Endpoint { // host byte order
    u32 ip{};
    u16 port{};
    bool operator==(const Endpoint&) const = default;
};

struct Offer {
    std::array<u8, 8> id{};
    std::array<u8, 32> key{};
    u8 slot{};      // this player's side of the match, 0 or 1
    Endpoint probe; // the server's port that sees this socket's public endpoint; port 0: not needed
    size_t samples{};
};

// The server's side, asked from the worker thread. Every call may block for a few seconds.
struct Server {
    std::function<std::optional<Offer>()> start;            // empty: this game stays on the relay
    std::function<std::optional<Endpoint>()> peer;          // empty: relay; port 0: ask again
    // Round-trip times over the direct path and over the relay; 0: no answer.
    // true: use the direct path.
    std::function<bool(const std::vector<int>& direct, const std::vector<int>& relay)> report;
    std::function<void()> lost;                             // the direct path stopped
    std::function<void(const std::string&)> log;            // never gets an address
};

using Sender = std::function<bool(std::span<const u8> packet, Endpoint to)>;

constexpr size_t PacketSize = 44;

// The server's ports for relayed one-on-one games (server17 components/GameServer/udp_relay.py).
constexpr bool IsRelayPort(u16 port) {
    return (port >= 32000 && port < 32300) || (port >= 32400 && port < 32768);
}

enum class Kind : u8 { Hello = 1, Ping = 2, Pong = 3, KeepAlive = 4, Fallback = 5 };
std::array<u8, PacketSize> Seal(const Offer& offer, Kind kind, u8 slot, u16 number);

class Path {
public:
    explicit Path(Server server);
    ~Path();

    // The game sends a datagram to a relay address. Returns where it must go.
    Endpoint OnSend(s32 socket, Endpoint relay, const std::function<Sender()>& sender);
    // A datagram arrived on a game socket. True: it was one of ours, the game must not see it.
    // Game data from the other player gets the relay's address in `from`.
    bool OnReceive(s32 socket, std::span<const u8> packet, Endpoint& from);

private:
    using Clock = std::chrono::steady_clock;
    struct Session {
        s32 socket{};
        Endpoint relay;
        Sender send;
        Clock::time_point last_send;
        Offer offer;
        Endpoint peer;
        bool offered = false;  // the offer is known
        bool measured = false; // the peer too
        bool proven = false;   // the other player answered over the direct path
        bool direct = false;   // the game's packets go to the peer
        bool closed = false;   // back on the relay for good
        bool told = false;     // the other player said so
        Clock::time_point last_heard;
        std::vector<Clock::time_point> sent;
        std::vector<int> ms;       // over the direct path
        std::vector<int> relay_ms; // over the relay
        size_t answers{};
    };

    void Run();
    void Measure(std::unique_lock<std::mutex>& lock, u64 number);
    void Watch(std::unique_lock<std::mutex>& lock, u64 number);
    bool Sleep(std::unique_lock<std::mutex>& lock, u64 number, std::chrono::milliseconds time,
               const std::function<bool()>& done = {});
    void Send(Kind kind, u16 number, Endpoint to);

    const Server server_;
    std::mutex mutex_;
    std::condition_variable changed_;
    Session session_;
    u64 number_ = 0; // of the current session
    bool stop_ = false;
    std::thread worker_;
};

// The one in use, set once at start. Null: every game stays on the relay.
inline std::atomic<Path*> g_path{};

} // namespace Core::Net::Direct
