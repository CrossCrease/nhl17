// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

// The direct path of one-on-one games over real UDP on loopback: two players' game sockets, a
// small relay between them, and a server that hands out the secret and the endpoints.

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cstring>
#include <memory>
#include <mutex>
#include <optional>
#include <span>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

#include "core/net/direct_path.h"
#include "core/net/host_net.h"

using namespace Core::Net;
using namespace std::chrono_literals;

namespace {

constexpr u32 Loopback = 0x7f000001;
constexpr size_t Samples = 12;

sockaddr_in Address(Direct::Endpoint endpoint) {
    sockaddr_in in{};
    in.sin_family = AF_INET;
    in.sin_addr.s_addr = htonl(endpoint.ip);
    in.sin_port = htons(endpoint.port);
    return in;
}

struct Udp {
    Udp() {
        Host::Error error{};
        socket = Host::CreateSocket(AF_INET, SOCK_DGRAM, IPPROTO_UDP, &error);
        auto in = Address({Loopback, 0});
        Host::Bind(socket, reinterpret_cast<sockaddr*>(&in), sizeof(in));
        socklen_t size = sizeof(in);
        getsockname(socket, reinterpret_cast<sockaddr*>(&in), &size);
        at = {Loopback, ntohs(in.sin_port)};
    }
    ~Udp() {
        Host::CloseSocket(socket);
    }
    bool Send(std::span<const u8> packet, Direct::Endpoint to) const {
        const auto in = Address(to);
        return Host::SendTo(socket, packet.data(), packet.size(), 0,
                            reinterpret_cast<const sockaddr*>(&in), sizeof(in))
                   .error == Host::Error::Ok;
    }
    // Empty when nothing arrives in that time.
    std::vector<u8> Receive(Direct::Endpoint* from, std::chrono::milliseconds time) const {
        std::vector<u8> packet(2048);
        if (Host::WaitOne(socket, Host::Readable, wake, Host::Clock::now() + time) !=
            Host::WaitResult::Ready) {
            return {};
        }
        sockaddr_in in{};
        socklen_t size = sizeof(in);
        const auto io = Host::RecvFrom(socket, packet.data(), packet.size(), 0,
                                       reinterpret_cast<sockaddr*>(&in), &size);
        packet.resize(io.error == Host::Error::Ok ? static_cast<size_t>(io.value) : 0);
        *from = {ntohl(in.sin_addr.s_addr), ntohs(in.sin_port)};
        return packet;
    }
    Host::NativeSocket socket;
    Host::WakeHandle wake;
    Direct::Endpoint at;
};

struct Match {
    std::mutex mutex;
    std::array<Direct::Endpoint, 2> seen{};
    std::array<std::vector<int>, 2> reports, relay_reports;
    std::atomic<bool> offered{true};
    std::atomic<bool> direct{true}; // the server's answer
    Udp probe;
    std::array<Udp, 2> relay; // relay[i]: where player i sends
    std::atomic<bool> stop{false};
    std::thread thread;

    Direct::Offer Offer(int slot) {
        Direct::Offer offer;
        offer.id.fill(7);
        offer.key.fill(9);
        offer.slot = static_cast<u8>(slot);
        offer.probe = probe.at;
        offer.samples = Samples;
        return offer;
    }
    void Start() {
        thread = std::thread([this] {
            std::array<Direct::Endpoint, 2> players{};
            while (!stop) {
                Direct::Endpoint from;
                if (const auto packet = probe.Receive(&from, 1ms);
                    packet.size() == Direct::PacketSize) {
                    const auto slot = packet[9];
                    if (slot < 2 &&
                        std::equal(packet.begin(), packet.end(),
                                   Direct::Seal(Offer(slot), Direct::Kind::Hello, slot, packet[11])
                                       .begin())) {
                        std::scoped_lock lock{mutex};
                        seen[slot] = from;
                    }
                }
                for (int i = 0; i < 2; ++i) {
                    const auto packet = relay[i].Receive(&from, 1ms);
                    if (!packet.empty()) {
                        players[i] = from;
                        if (players[1 - i].port) {
                            relay[1 - i].Send(packet, players[1 - i]);
                        }
                    }
                }
            }
        });
    }
    ~Match() {
        stop = true;
        thread.join();
    }
};

struct Player {
    Player(Match& match_, int slot_) : match(match_), slot(slot_), path(Server()) {
        thread = std::thread([this] {
            u8 count = 0;
            while (!stop) {
                if (playing) {
                    const std::array<u8, 5> data{'g', 'a', 'm', 'e', ++count};
                    const auto to = path.OnSend(3, match.relay[slot].at, [this] {
                        return [this](std::span<const u8> packet, Direct::Endpoint where) {
                            return blocked || udp.Send(packet, where);
                        };
                    });
                    straight = to != match.relay[slot].at;
                    if (!(blocked && straight)) {
                        udp.Send(data, to);
                    }
                }
                Direct::Endpoint from;
                for (int i = 0; i < 8; ++i) {
                    const auto packet = udp.Receive(&from, 5ms);
                    if (packet.empty()) {
                        break;
                    }
                    const bool direct = from != match.relay[slot].at;
                    if (!path.OnReceive(3, packet, from)) {
                        // The game only ever sees the relay's address and its own kind of data.
                        if (from == match.relay[slot].at && packet.size() == 5) {
                            ++(direct ? game_direct : game_relay);
                        } else {
                            ++foreign;
                        }
                    }
                }
            }
        });
    }
    ~Player() {
        stop = true;
        thread.join();
    }
    Direct::Server Server() {
        Direct::Server server;
        server.start = [this]() -> std::optional<Direct::Offer> {
            return match.offered ? std::optional{match.Offer(slot)} : std::nullopt;
        };
        server.peer = [this]() -> std::optional<Direct::Endpoint> {
            for (int i = 0; i < 20; ++i) {
                {
                    std::scoped_lock lock{match.mutex};
                    if (match.seen[0].port && match.seen[1].port) {
                        return match.seen[1 - slot];
                    }
                }
                std::this_thread::sleep_for(20ms);
            }
            return Direct::Endpoint{};
        };
        server.report = [this](const std::vector<int>& ms, const std::vector<int>& relay) {
            std::scoped_lock lock{match.mutex};
            match.reports[slot] = ms;
            match.relay_reports[slot] = relay;
            return match.direct.load();
        };
        server.lost = [this] { lost = true; };
        server.log = [this](const std::string& line) {
            std::scoped_lock lock{match.mutex};
            log += line;
        };
        return server;
    }
    Match& match;
    const int slot;
    Udp udp;
    std::atomic<bool> blocked{false}; // nothing leaves on the direct path
    std::atomic<bool> playing{true}, straight{false}, lost{false}, stop{false};
    std::atomic<int> game_direct{0}, game_relay{0}, foreign{0};
    std::string log;
    Direct::Path path;
    std::thread thread;
};

template <typename F>
bool Until(F done, std::chrono::milliseconds time = 8s) {
    for (const auto end = std::chrono::steady_clock::now() + time;
         std::chrono::steady_clock::now() < end;) {
        if (done()) {
            return true;
        }
        std::this_thread::sleep_for(10ms);
    }
    return done();
}

class DirectPathTest : public ::testing::Test {
protected:
    void SetUp() override {
        ASSERT_TRUE(Host::Initialize());
        match.Start();
    }
    std::vector<int> Report(int slot) {
        std::scoped_lock lock{match.mutex};
        return match.reports[slot];
    }
    Match match;
};

} // namespace

TEST_F(DirectPathTest, PacketMatchesTheServer) {
    // Computed with Python hmac: magic, kind, slot, number, match id, reserved, first 16 bytes.
    Direct::Offer offer;
    for (size_t i = 0; i < offer.key.size(); ++i) {
        offer.key[i] = static_cast<u8>(i);
    }
    for (size_t i = 0; i < offer.id.size(); ++i) {
        offer.id[i] = static_cast<u8>(i);
    }
    const auto packet = Direct::Seal(offer, Direct::Kind::Ping, 1, 7);
    const std::array<u8, Direct::PacketSize> expected{
        0x43, 0x43, 0x31, 0x37, 0x44, 0x49, 0x52, 0x31, 0x02, 0x01, 0x00, 0x07, 0x00, 0x01, 0x02,
        0x03, 0x04, 0x05, 0x06, 0x07, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x20, 0x64,
        0x11, 0x89, 0xb3, 0x8d, 0x33, 0x8b, 0xa2, 0xab, 0xa3, 0xf9, 0x6f, 0x07, 0xaf, 0x7c};
    EXPECT_EQ(packet, expected);
}

TEST_F(DirectPathTest, SwitchesWhenTheServerSaysDirect) {
    Player one{match, 0}, two{match, 1};
    ASSERT_TRUE(Until([&] { return one.straight && two.straight; }));
    for (int slot : {0, 1}) {
        const auto ms = Report(slot);
        ASSERT_EQ(ms.size(), Samples);
        EXPECT_GT(std::ranges::count_if(ms, [](int v) { return v > 0; }), 9);
        std::scoped_lock lock{match.mutex};
        const auto& relay = match.relay_reports[slot]; // measured in the same seconds
        ASSERT_EQ(relay.size(), Samples);
        EXPECT_GT(std::ranges::count_if(relay, [](int v) { return v > 0; }), 9);
    }
    const int before = one.game_direct;
    EXPECT_TRUE(Until([&] { return one.game_direct > before + 20 && two.game_direct > 20; }));
    EXPECT_EQ(one.foreign + two.foreign, 0);
    EXPECT_EQ(one.log.find("127."), std::string::npos);
}

TEST_F(DirectPathTest, StaysOnTheRelay) {
    match.direct = false;
    Player one{match, 0}, two{match, 1};
    ASSERT_TRUE(Until([&] { return !Report(0).empty() && !Report(1).empty(); }));
    std::this_thread::sleep_for(500ms);
    EXPECT_FALSE(one.straight || two.straight);
    EXPECT_EQ(one.game_direct + two.game_direct, 0);
    EXPECT_GT(std::min(one.game_relay.load(), two.game_relay.load()), 10);
    EXPECT_EQ(one.foreign + two.foreign, 0);
}

TEST_F(DirectPathTest, NoOfferNoMeasurement) {
    match.offered = false; // an older server, direct connections off, or a dedicated game
    Player one{match, 0}, two{match, 1};
    std::this_thread::sleep_for(1s);
    EXPECT_TRUE(Report(0).empty() && Report(1).empty());
    EXPECT_FALSE(one.straight || two.straight);
    EXPECT_GT(one.game_relay, 5);
}

TEST_F(DirectPathTest, OneDirectionBlockedReportsNothingUsable) {
    match.direct = false;
    Player one{match, 0}, two{match, 1};
    // Player 2's HELLO must still arrive: block only once both endpoints are known.
    ASSERT_TRUE(Until([&] {
        std::scoped_lock lock{match.mutex};
        return match.seen[0].port && match.seen[1].port;
    }));
    two.blocked = true;
    ASSERT_TRUE(Until([&] { return !Report(0).empty() && !Report(1).empty(); }));
    for (int slot : {0, 1}) {
        const auto ms = Report(slot);
        EXPECT_LE(std::ranges::count_if(ms, [](int v) { return v > 0; }), 2);
    }
    EXPECT_FALSE(one.straight || two.straight);
}

TEST_F(DirectPathTest, GoesBackToTheRelayWhenTheDirectPathStops) {
    Player one{match, 0}, two{match, 1};
    ASSERT_TRUE(Until([&] { return one.straight && two.straight; }));
    ASSERT_TRUE(Until([&] { return one.game_direct > 10 && two.game_direct > 10; }));
    one.blocked = true; // from now on nothing from player 1 arrives directly
    ASSERT_TRUE(Until([&] { return !one.straight && !two.straight; }));
    EXPECT_TRUE(Until([&] { return one.lost && two.lost; }));
    one.blocked = false;
    const int first = one.game_relay, second = two.game_relay;
    EXPECT_TRUE(Until([&] { return one.game_relay > first + 10 && two.game_relay > second + 10; }));
    EXPECT_FALSE(one.straight || two.straight); // for good
    EXPECT_EQ(one.foreign + two.foreign, 0);
}

TEST_F(DirectPathTest, StrangersAreNotAnswered) {
    Player one{match, 0}, two{match, 1};
    ASSERT_TRUE(Until([&] { return one.straight && two.straight; }));
    Udp stranger;
    // A correct packet from a wrong address, and one with a wrong secret.
    stranger.Send(Direct::Seal(match.Offer(1), Direct::Kind::Ping, 1, 1), one.udp.at);
    auto wrong = match.Offer(1);
    wrong.key.fill(1);
    stranger.Send(Direct::Seal(wrong, Direct::Kind::Ping, 1, 1), one.udp.at);
    Direct::Endpoint from;
    EXPECT_TRUE(stranger.Receive(&from, 200ms).empty());
    // The game sees only the one that is not from this match.
    EXPECT_TRUE(Until([&] { return one.foreign == 1; }));
    EXPECT_TRUE(one.straight);
}

TEST_F(DirectPathTest, ProbesBeforeThePeerIsKnownNeverReachTheGame) {
    Player one{match, 0}; // the other player never asks: this one has the offer, but no peer
    std::this_thread::sleep_for(300ms);
    Udp early;
    for (u16 i = 0; i < 5; ++i) {
        early.Send(Direct::Seal(match.Offer(1), Direct::Kind::Ping, 1, i), one.udp.at);
    }
    std::this_thread::sleep_for(200ms);
    EXPECT_EQ(one.foreign, 0);
    EXPECT_FALSE(one.straight);
}

TEST(DirectPathPorts, OnlyTheServersRelayPorts) {
    for (u16 port : {32000, 32299, 32400, 32767}) {
        EXPECT_TRUE(Direct::IsRelayPort(port));
    }
    for (u16 port : {3659, 31316, 31317, 31999, 32300, 32399, 32768}) {
        EXPECT_FALSE(Direct::IsRelayPort(port));
    }
}
