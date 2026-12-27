// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <cstring>
#include <string>

#include <openssl/crypto.h>
#include <openssl/evp.h>
#include <openssl/hmac.h>

#include "core/net/direct_path.h"

namespace Core::Net::Direct {

using namespace std::chrono_literals;

namespace {

constexpr std::array<u8, 8> Magic{'C', 'C', '1', '7', 'D', 'I', 'R', '1'};
constexpr size_t MacSize = 16;
constexpr size_t BodySize = PacketSize - MacSize;
constexpr u16 PunchNumber = 0xffff;  // pings that only open the way, not measured
constexpr auto Interval = 100ms;     // between pings, as between the relay probes
constexpr auto LongestReply = 650ms; // as for the relay probes
constexpr auto PunchTime = 2000ms;   // no answer by then: no direct path
constexpr auto WatchInterval = 250ms;
constexpr auto RelayKeepAlive = 10s;  // keeps the relay and the router's mapping to it open
constexpr auto SilenceLimit = 2500ms; // the direct path stopped
constexpr auto FlowGap = 1s;          // a new destination counts once the old one is this quiet
constexpr auto GameOver = 10s;        // the game stopped sending
constexpr int PeerRounds = 20; // the other game can load slower

} // namespace

// magic 8, kind 1, slot 1, number 2, match id 8, reserved 8, then the first 16 bytes of
// HMAC-SHA256.
std::array<u8, PacketSize> Seal(const Offer& offer, Kind kind, u8 slot, u16 number) {
    std::array<u8, PacketSize> packet{};
    std::copy(Magic.begin(), Magic.end(), packet.begin());
    packet[8] = static_cast<u8>(kind);
    packet[9] = slot;
    packet[10] = static_cast<u8>(number >> 8);
    packet[11] = static_cast<u8>(number);
    std::copy(offer.id.begin(), offer.id.end(), packet.begin() + 12);
    std::array<u8, EVP_MAX_MD_SIZE> digest{};
    unsigned int size = 0;
    HMAC(EVP_sha256(), offer.key.data(), static_cast<int>(offer.key.size()), packet.data(),
         BodySize, digest.data(), &size);
    std::copy_n(digest.begin(), MacSize, packet.begin() + BodySize);
    return packet;
}

Path::Path(Server server) : server_(std::move(server)), worker_([this] { Run(); }) {}

Path::~Path() {
    {
        std::scoped_lock lock{mutex_};
        stop_ = true;
    }
    changed_.notify_all();
    worker_.join();
}

Endpoint Path::OnSend(s32 socket, Endpoint relay, const std::function<Sender()>& sender) {
    std::scoped_lock lock{mutex_};
    const auto now = Clock::now();
    const bool same = number_ != 0 && session_.socket == socket && session_.relay == relay;
    const auto quiet = now - session_.last_send;
    if (number_ == 0 || (same ? quiet > GameOver : quiet > FlowGap)) {
        session_ = Session{.socket = socket, .relay = relay, .send = sender(), .last_send = now};
        ++number_;
        changed_.notify_all();
        return relay;
    }
    if (!same) {
        return relay;
    }
    session_.last_send = now;
    return session_.direct ? session_.peer : relay;
}

bool Path::OnReceive(s32 socket, std::span<const u8> packet, Endpoint& from) {
    std::scoped_lock lock{mutex_};
    Session& s = session_;
    if (!s.offered || socket != s.socket) {
        return false;
    }
    const bool from_peer = s.measured && from == s.peer;
    const bool from_relay = from == s.relay;
    if (packet.size() == PacketSize && std::equal(Magic.begin(), Magic.end(), packet.begin())) {
        const auto kind = static_cast<Kind>(packet[8]);
        const u16 number = static_cast<u16>(packet[10] << 8 | packet[11]);
        // The sender must be the other player: an own packet sent back counts for nothing.
        const auto expected = Seal(s.offer, kind, s.offer.slot ^ 1, number);
        if (CRYPTO_memcmp(expected.data(), packet.data(), PacketSize) == 0) {
            // The other player can be a moment ahead of us: never for the game, whatever the source.
            if (!s.measured || (!from_peer && !from_relay)) {
                return true;
            }
            const auto note = [&](std::vector<int>& times) {
                if (number >= s.sent.size() || times[number] != 0) {
                    return false;
                }
                const auto time = Clock::now() - s.sent[number];
                if (time >= LongestReply) {
                    return false;
                }
                times[number] =
                    1 + static_cast<int>(
                            std::chrono::duration_cast<std::chrono::milliseconds>(time).count());
                return true;
            };
            if (!from_peer) {
                if (kind == Kind::Ping) {
                    Send(Kind::Pong, number, s.relay);
                } else if (kind == Kind::Pong) {
                    if (note(s.relay_ms)) {
                        ++s.answers;
                    }
                    changed_.notify_all();
                } else if (kind == Kind::Fallback && !s.closed) {
                    s.told = true;
                    s.direct = false;
                    changed_.notify_all();
                }
                return true;
            }
            if (s.closed) {
                return true; // no answer: the other player notices and goes back to the relay too
            }
            if (kind == Kind::Ping) {
                Send(Kind::Pong, number, s.peer);
                s.last_heard = Clock::now();
            } else if (kind == Kind::Pong) {
                s.last_heard = Clock::now();
                s.proven = true;
                if (note(s.ms)) {
                    ++s.answers;
                }
                changed_.notify_all();
            }
            return true;
        }
    }
    if (from_peer && s.proven) {
        from = s.relay; // game data; the other player can be a moment ahead of us
    }
    return false;
}

void Path::Send(Kind kind, u16 number, Endpoint to) {
    const auto packet = Seal(session_.offer, kind, session_.offer.slot, number);
    session_.send(packet, to);
}

// False when this session is over.
bool Path::Sleep(std::unique_lock<std::mutex>& lock, u64 number, std::chrono::milliseconds time,
                 const std::function<bool()>& done) {
    changed_.wait_for(lock, time, [&] { return stop_ || number_ != number || (done && done()); });
    return !stop_ && number_ == number;
}

void Path::Run() {
    std::unique_lock lock{mutex_};
    u64 seen = 0;
    while (!stop_) {
        changed_.wait(lock, [&] { return stop_ || number_ != seen; });
        if (stop_) {
            return;
        }
        seen = number_;
        Measure(lock, seen);
        if (!stop_ && number_ == seen && session_.direct) {
            Watch(lock, seen);
        }
    }
}

void Path::Measure(std::unique_lock<std::mutex>& lock, u64 number) {
    const auto current = [&] { return !stop_ && number_ == number; };
    lock.unlock();
    const auto offer = server_.start();
    lock.lock();
    if (!offer || !current()) {
        return;
    }
    session_.offer = *offer;
    session_.offered = true;

    // Show the server this socket's public endpoint, then wait for the other player's. Port 0: the
    // relay knows it already.
    std::optional<Endpoint> peer;
    for (int round = 0; round < PeerRounds; ++round) {
        for (u16 i = 0; i < 3 && offer->probe.port != 0; ++i) {
            Send(Kind::Hello, i, offer->probe);
            if (!Sleep(lock, number, 30ms)) {
                return;
            }
        }
        lock.unlock();
        peer = server_.peer();
        lock.lock();
        if (!peer || !current()) {
            return;
        }
        if (peer->port != 0) {
            break;
        }
        if (!Sleep(lock, number, Interval)) {
            return;
        }
    }
    if (peer->port == 0) {
        return;
    }
    Session& s = session_;
    s.peer = *peer;
    s.sent.reserve(offer->samples);
    s.ms.assign(offer->samples, 0);
    s.relay_ms.assign(offer->samples, 0);
    s.measured = true;

    // Both routers must see an outgoing packet first, so the first pings can get lost.
    for (auto end = Clock::now() + PunchTime; !s.proven && Clock::now() < end;) {
        Send(Kind::Ping, PunchNumber, s.peer);
        if (!Sleep(lock, number, Interval, [&] { return s.proven; })) {
            return;
        }
    }
    if (s.proven) {
        for (size_t i = 0; i < offer->samples; ++i) {
            s.sent.push_back(Clock::now());
            Send(Kind::Ping, static_cast<u16>(i), s.peer);
            Send(Kind::Ping, static_cast<u16>(i), s.relay);
            if (!Sleep(lock, number, Interval)) {
                return;
            }
        }
        if (!Sleep(lock, number, LongestReply, [&] { return s.answers == 2 * offer->samples; })) {
            return;
        }
    }
    const auto ms = s.ms;
    const auto relay_ms = s.relay_ms;
    lock.unlock();
    const bool direct = server_.report(ms, relay_ms);
    lock.lock();
    if (!current()) {
        return;
    }
    const auto describe = [](std::vector<int> times) {
        std::erase(times, 0);
        std::ranges::sort(times);
        return times.empty() ? std::string{"no answer"}
                             : std::to_string(times[times.size() / 2]) + " ms (" +
                                   std::to_string(times.size()) + " answers)";
    };
    server_.log("One-on-one game: direct path " + describe(ms) + ", relay " + describe(relay_ms) +
                "; using the " + (direct && !s.told ? "direct path" : "relay"));
    s.direct = direct && !s.told;
    s.last_heard = Clock::now();
}

void Path::Watch(std::unique_lock<std::mutex>& lock, u64 number) {
    Session& s = session_;
    auto keep_alive = Clock::now();
    while (Clock::now() - s.last_send < GameOver) {
        const auto now = Clock::now();
        const bool silent = now - s.last_heard > SilenceLimit;
        if (silent || s.told) {
            s.direct = false;
            s.closed = true;
            if (silent) {
                for (u16 i = 0; i < 3; ++i) {
                    Send(Kind::Fallback, i, s.relay);
                }
            }
            lock.unlock();
            server_.log("One-on-one game: the direct path stopped, back on the relay");
            server_.lost();
            lock.lock();
            return;
        }
        Send(Kind::Ping, PunchNumber, s.peer);
        if (now >= keep_alive) {
            Send(Kind::KeepAlive, 0, s.relay);
            keep_alive = now + RelayKeepAlive;
        }
        if (!Sleep(lock, number, WatchInterval, [&] { return s.told; })) {
            return;
        }
    }
    s.direct = false; // the game is over
    s.closed = true;
}

} // namespace Core::Net::Direct
