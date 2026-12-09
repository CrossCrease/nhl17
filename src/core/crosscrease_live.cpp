// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_live.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "core/libraries/np/np_handler/np_handler.h"

#if defined(_WIN32)
#ifndef WIN32_LEAN_AND_MEAN
#define WIN32_LEAN_AND_MEAN
#endif
#include <windows.h>
#else
#include <sys/uio.h>
#include <unistd.h>
#endif

namespace CrossCreaseLive {
namespace {

using Clock = std::chrono::steady_clock;
using Json = nlohmann::json;

// Static data of one NHL 17 executable, as offsets from its load base (ELF vaddr). Found on a
// running game (research notes: documents/live-rink.md).
struct Layout {
    const char* version;
    u64 check;      // the text "Game_Clock" (the executable is this version)
    u64 rink_half;  // float 12.954: half the rink's width in metres
    u64 ticks;      // int32: clock ticks left in the period, 30 per displayed second
    u64 period;     // int32: period, counted from 0
    u64 puck;       // float X, Y, Z: puck position (metres)
    u64 slots;      // 14 players x 0x720: float X, Y, Z first; int32 active at -0x130, team at -0x12c
    u64 binding;    // vtable of the scoreboard's name -> value bindings
    u64 value;      // vtable of a value record (at record - 0x20)
};
constexpr std::array<Layout, 2> LAYOUTS{{
    {"1.08", 0x33476eb, 0x4757a4c, 0x4757a70, 0x46acd70, 0x4787590, 0x472f2e0, 0x3e0a5f0,
     0x3ef9bf8},
    // 1.00: candidates in documents/live-rink.md; off until checked on a running 1.00 game.
    {"1.00", 0, 0, 0, 0, 0, 0, 0, 0},
}};
constexpr int SLOT_COUNT = 14;
constexpr u64 SLOT_SIZE = 0x720;
constexpr u64 SLOT_ACTIVE = 0x130; // before the position
constexpr u64 SLOT_TEAM = 0x12c;

constexpr auto SAMPLE_EVERY = std::chrono::milliseconds(16);
constexpr s64 STOPPED_MS = 1500; // clock still this long: a stoppage (the next tick is a faceoff drop)
constexpr s64 STILL_FRAME_MS = 250;
constexpr s64 MIN_FRAME_MS = 30;   // about 30 frames a second, as the website plays them back
constexpr auto SEND_EVERY = std::chrono::milliseconds(500);
constexpr size_t MAX_FRAMES = 120;

// A goal: the puck inside a net (behind a goal line at +-27.13 m, between the posts at +-0.915 m,
// less than the net's 1.12 m depth) while the clock runs, and the clock stops soon after.
constexpr float GOAL_LINE = 27.13f, NET_DEPTH = 1.12f, NET_HALF_WIDTH = 0.95f;
constexpr s64 GOAL_STOP_MS = 2000, GOAL_STILL_MS = 600;

// Team stats: the scoreboard binds stat names (FNV-1 32-bit hash) to value records; a record holds
// the [home, away] int32 pair. Found by scanning the guest heap.
constexpr u64 HEAP_FROM = 0x7000000000, HEAP_TO = 0x7100000000;
constexpr auto STATS_EVERY = std::chrono::milliseconds(250);
constexpr auto STATS_RETRY = std::chrono::seconds(10);
constexpr auto STATS_MORE = std::chrono::seconds(60); // look again for stats not bound yet
struct StatName {
    const char* key;
    const char* name;
};
constexpr std::array<StatName, 11> STATS{{{"score", "Team_Score"},
                                          {"shots", "Team_TotalShots"},
                                          {"hits", "Team_Hits"},
                                          {"blocked", "Team_BlockedShots"},
                                          {"passes", "Team_PassAttempts"},
                                          {"passesDone", "Team_PassCompletions"},
                                          {"faceoffs", "Team_FaceoffsWon"},
                                          {"attack", "Team_TimeOfPosession"},
                                          {"pim", "Team_PenaltyMin"},
                                          {"ppGoals", "Team_PPGoals"},
                                          {"ppChances", "Team_PPChances"}}};

struct Sample {
    s32 ticks = 0;
    s32 period = 0;
    float puck_x = 0, puck_z = 0;
};

struct Batch {
    s32 period = -1;
    s32 ticks = 0;
    std::string home_defends;
    std::vector<Json> puck;
    std::vector<Json> skaters;
    std::vector<Json> goals;
    std::vector<Json> stats;
};

std::mutex g_mutex;
Batch g_batch;
std::atomic<bool> g_started{false};
std::atomic<u32> g_match{0};
std::atomic<int> g_answer{0}; // last reply: 0 none yet, 1 live, 2 not live, 3 busy, 4 refused
std::atomic<bool> g_logged_live{false};

bool ReadGuest(u64 address, void* out, size_t size) {
#if defined(_WIN32)
    SIZE_T got = 0;
    return ReadProcessMemory(GetCurrentProcess(), reinterpret_cast<LPCVOID>(address), out, size,
                             &got) != 0 &&
           got == size;
#else
    iovec local{out, size};
    iovec remote{reinterpret_cast<void*>(address), size};
    return process_vm_readv(getpid(), &local, 1, &remote, 1, 0) == static_cast<ssize_t>(size);
#endif
}

int Decimetres(float metres) {
    return static_cast<int>(std::lround(metres * 10.0f));
}

bool Plausible(float x, float z) {
    return std::isfinite(x) && std::isfinite(z) && std::fabs(x) <= 13.5f && std::fabs(z) <= 31.0f;
}

bool ReadSample(u64 base, const Layout& l, Sample* sample) {
    float half = 0;
    if (!ReadGuest(base + l.rink_half, &half, 4) || std::fabs(half - 12.954f) > 0.001f) {
        return false;
    }
    float puck[3]{};
    if (!ReadGuest(base + l.ticks, &sample->ticks, 4) ||
        !ReadGuest(base + l.period, &sample->period, 4) ||
        !ReadGuest(base + l.puck, puck, sizeof(puck))) {
        return false;
    }
    if (sample->ticks < 0 || sample->ticks > 216000 || sample->period < 0 || sample->period > 9 ||
        !Plausible(puck[0], puck[2])) {
        return false;
    }
    sample->puck_x = puck[0];
    sample->puck_z = puck[2];
    return true;
}

// Active players (goalies included) as [x, z, ...] in decimetres per team, plus each team's mean Z
// in metres of its skaters (goalies left out).
bool ReadPlayers(u64 base, const Layout& l, Json* home, Json* away, float* home_z, float* away_z,
                 int* home_n, int* away_n) {
    *home = Json::array();
    *away = Json::array();
    float sum[2]{};
    int count[2]{}, players[2]{};
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        const u64 at = base + l.slots + slot * SLOT_SIZE;
        s32 head[2]{};
        float pos[3]{};
        if (!ReadGuest(at - SLOT_ACTIVE, head, sizeof(head)) || !ReadGuest(at, pos, sizeof(pos))) {
            return false;
        }
        if (head[0] != 1 || (head[1] != 0 && head[1] != 1) || !Plausible(pos[0], pos[2])) {
            continue;
        }
        const int team = head[1];
        if (players[team] >= 7) {
            continue;
        }
        Json& list = team == 0 ? *home : *away;
        list.push_back(Decimetres(pos[0]));
        list.push_back(Decimetres(pos[2]));
        players[team]++;
        if (slot % 7 != 0) { // the first slot of each team is its goalie
            sum[team] += pos[2];
            count[team]++;
        }
    }
    *home_n = count[0];
    *away_n = count[1];
    *home_z = count[0] > 0 ? sum[0] / static_cast<float>(count[0]) : 0.0f;
    *away_z = count[1] > 0 ? sum[1] / static_cast<float>(count[1]) : 0.0f;
    return true;
}

// At a faceoff drop the teams stand in a known way. Centre ice: each team in its own half. End-zone
// dot: the defending team stands deeper towards its own goal.
std::string HomeDefendsFromDrop(float puck_x, float puck_z, float home_z, float away_z) {
    if (std::fabs(puck_x) < 1.5f && std::fabs(puck_z) < 1.5f) {
        return home_z > away_z ? "+z" : "-z";
    }
    if (std::fabs(puck_z) > 15.0f) {
        const float end = puck_z > 0 ? 1.0f : -1.0f;
        const bool home_deeper = end * (home_z - away_z) > 0;
        return (home_deeper == (end > 0)) ? "+z" : "-z";
    }
    return {};
}

void SampleLoop(u64 base, const Layout* layout, Clock::time_point start) {
    const Layout& l = *layout;
    s32 last_ticks = -1, last_period = -1;
    s64 tick_ms = 0;
    bool in_match = false;
    std::string home_defends;
    Json last_frame;
    s64 last_kept = 0;
    s64 net_ms = -1;
    int net_end = 0;
    s32 net_ticks = 0;
    bool goal_sent = false;
    u32 matches = 0;
    auto next = Clock::now();
    for (;;) {
        next += SAMPLE_EVERY;
        const auto late = Clock::now();
        if (next < late) {
            next = late;
        }
        std::this_thread::sleep_until(next);
        Sample sample;
        Json home, away;
        float home_z = 0, away_z = 0;
        int home_n = 0, away_n = 0;
        const bool ok = ReadSample(base, l, &sample) &&
                        ReadPlayers(base, l, &home, &away, &home_z, &away_z, &home_n, &away_n) &&
                        home.size() >= 6 && away.size() >= 6; // a match: three players a side
        if (!ok) {
            if (in_match) {
                in_match = false;
                g_match.store(0);
                std::lock_guard lock(g_mutex);
                g_batch = Batch{};
                LOG_INFO(NpHandler, "CrossCrease live: match over");
            }
            last_ticks = -1;
            last_frame = Json();
            net_ms = -1;
            continue;
        }
        if (!in_match) {
            in_match = true;
            g_match.store(++matches);
            LOG_INFO(NpHandler, "CrossCrease live: match found (NHL 17 {})", l.version);
        }
        const s64 ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        if (sample.period != last_period) {
            last_period = sample.period;
            home_defends.clear(); // Ends swap every period.
        }
        const bool moving = last_ticks >= 0 && sample.ticks != last_ticks;
        const bool dropped = moving && ms - tick_ms >= STOPPED_MS;
        if (dropped && home_n >= 3 && away_n >= 3) {
            const auto side = HomeDefendsFromDrop(sample.puck_x, sample.puck_z, home_z, away_z);
            if (!side.empty()) {
                home_defends = side;
            }
        }
        // The clock shows whole seconds: it moves 1-5 times a second while it runs.
        if (moving || last_ticks < 0) {
            tick_ms = ms;
        }
        last_ticks = sample.ticks;

        const float depth = std::fabs(sample.puck_z) - GOAL_LINE;
        if (ms - tick_ms < 1100 && depth > 0.0f && depth < NET_DEPTH &&
            std::fabs(sample.puck_x) < NET_HALF_WIDTH) {
            if (net_ms < 0 || ms - net_ms > GOAL_STOP_MS) {
                goal_sent = false;
            }
            net_ms = ms;
            net_end = sample.puck_z > 0 ? 1 : -1;
            net_ticks = sample.ticks;
        }
        Json goal;
        if (net_ms >= 0 && !goal_sent && ms - net_ms <= GOAL_STOP_MS + 1100 &&
            ms - tick_ms >= 1100 + GOAL_STILL_MS) {
            goal_sent = true;
            goal = Json::array({net_ms, sample.period, net_ticks, net_end > 0 ? "+z" : "-z"});
            LOG_INFO(NpHandler, "CrossCrease live: goal in the {} net",
                     net_end > 0 ? "+z" : "-z");
        }
        if (net_ms >= 0 && ms - net_ms > GOAL_STOP_MS + 1100) {
            net_ms = -1;
        }

        Json frame = Json::array({sample.ticks, Decimetres(sample.puck_x),
                                  Decimetres(sample.puck_z), home, away});
        const bool moved = frame != last_frame;
        std::lock_guard lock(g_mutex);
        g_batch.period = sample.period;
        g_batch.ticks = sample.ticks;
        g_batch.home_defends = home_defends;
        if (!goal.is_null()) {
            g_batch.goals.push_back(std::move(goal));
        }
        if (ms - last_kept < MIN_FRAME_MS || (!moved && ms - last_kept < STILL_FRAME_MS)) {
            continue;
        }
        last_frame = std::move(frame);
        last_kept = ms;
        g_batch.puck.push_back(Json::array({ms, sample.ticks, Decimetres(sample.puck_x),
                                            Decimetres(sample.puck_z)}));
        if (g_batch.puck.size() > MAX_FRAMES) {
            g_batch.puck.erase(g_batch.puck.begin());
        }
        g_batch.skaters.push_back(Json::array({ms, std::move(home), std::move(away)}));
        if (g_batch.skaters.size() > MAX_FRAMES) {
            g_batch.skaters.erase(g_batch.skaters.begin());
        }
    }
}

u32 Fnv1(const char* text) {
    u32 hash = 0x811c9dc5u;
    for (; *text != 0; text++) {
        hash = (hash * 0x01000193u) ^ static_cast<u8>(*text);
    }
    return hash;
}

// Value records of the stats the scoreboard has bound, 0 where none is bound yet. Several bindings
// may name the same stat; the live ones carry the flag word 1 << 32, and agree on one record.
void FindStats(u64 base, const Layout& l, std::array<u64, STATS.size()>* records) {
    const u64 binding = base + l.binding;
    std::array<u32, STATS.size()> hashes{};
    for (size_t i = 0; i < STATS.size(); i++) {
        hashes[i] = Fnv1(STATS[i].name);
    }
    std::array<std::vector<u64>, STATS.size()> found;
    std::vector<u64> chunk(512 * 1024);
#if defined(_WIN32)
    MEMORY_BASIC_INFORMATION info{};
    for (u64 at = HEAP_FROM;
         at < HEAP_TO && VirtualQuery(reinterpret_cast<LPCVOID>(at), &info, sizeof(info)) != 0;
         at = reinterpret_cast<u64>(info.BaseAddress) + info.RegionSize) {
        if (info.State != MEM_COMMIT ||
            (info.Protect != PAGE_READWRITE && info.Protect != PAGE_EXECUTE_READWRITE)) {
            continue;
        }
        const u64 from = reinterpret_cast<u64>(info.BaseAddress), to = from + info.RegionSize;
#else
    for (u64 from = HEAP_FROM, to = HEAP_TO; from < to; from = to) {
#endif
        for (u64 part = from; part < to; part += chunk.size() * 8) {
            const size_t words = static_cast<size_t>(std::min<u64>(chunk.size(), (to - part) / 8));
            if (!ReadGuest(part, chunk.data(), words * 8)) {
                continue;
            }
            for (size_t w = 1; w + 2 < words; w++) {
                if (chunk[w] != binding || chunk[w + 2] != (1ull << 32) || chunk[w - 1] >> 32 != 0) {
                    continue;
                }
                const u32 hash = static_cast<u32>(chunk[w - 1]);
                for (size_t k = 0; k < hashes.size(); k++) {
                    if (hash == hashes[k]) {
                        found[k].push_back(chunk[w + 1]);
                    }
                }
            }
        }
    }
    for (size_t k = 0; k < STATS.size(); k++) {
        u64 best = 0;
        size_t best_count = 0;
        for (const u64 record : found[k]) {
            const size_t n = std::count(found[k].begin(), found[k].end(), record);
            if (n > best_count) {
                best = record;
                best_count = n;
            }
        }
        if (best != 0) {
            (*records)[k] = best;
        }
    }
}

// The current values of the found records; false when a record is gone (then look again).
bool ReadStats(u64 base, const Layout& l, const std::array<u64, STATS.size()>& records,
               Json* values) {
    *values = Json::object();
    for (size_t i = 0; i < STATS.size(); i++) {
        if (records[i] == 0) {
            continue;
        }
        u64 head = 0;
        s32 pair[2]{};
        if (!ReadGuest(records[i] - 0x20, &head, 8) || head != base + l.value ||
            !ReadGuest(records[i], pair, sizeof(pair)) || pair[0] < 0 || pair[1] < 0 ||
            pair[0] > 100000 || pair[1] > 100000) {
            return false;
        }
        (*values)[STATS[i].key] = Json::array({pair[0], pair[1]});
    }
    return !values->empty();
}

void StatsLoop(u64 base, const Layout* layout, Clock::time_point start) {
    const Layout& l = *layout;
    std::array<u64, STATS.size()> records{};
    u32 found_for = 0;
    Clock::time_point next_scan = Clock::now();
    Json last;
    for (;;) {
        std::this_thread::sleep_for(STATS_EVERY);
        const u32 match = g_match.load();
        if (match == 0) {
            found_for = 0;
            records = {};
            last = Json();
            continue;
        }
        Json values;
        const bool complete = std::all_of(records.begin(), records.end(), [](u64 r) { return r; });
        if (found_for != match || !ReadStats(base, l, records, &values) ||
            (!complete && Clock::now() >= next_scan)) {
            if (Clock::now() < next_scan) {
                continue;
            }
            if (found_for != match) {
                records = {};
            }
            FindStats(base, l, &records);
            const bool have = records[0] != 0; // the score at least
            next_scan = Clock::now() + (have ? STATS_MORE : STATS_RETRY);
            if (!have || !ReadStats(base, l, records, &values)) {
                found_for = 0;
                continue;
            }
            if (found_for != match) {
                LOG_INFO(NpHandler, "CrossCrease live: team stats found");
            }
            found_for = match;
        }
        if (values == last) {
            continue;
        }
        last = values;
        const s64 ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        std::lock_guard lock(g_mutex);
        g_batch.stats.push_back(Json::array({ms, values}));
        if (g_batch.stats.size() > 20) {
            g_batch.stats.erase(g_batch.stats.begin());
        }
    }
}

std::string RunId() {
    std::random_device rd;
    std::mt19937_64 random((static_cast<u64>(rd()) << 32) ^ rd() ^
                           static_cast<u64>(Clock::now().time_since_epoch().count()));
    char text[17]{};
    std::snprintf(text, sizeof(text), "%016llx", static_cast<unsigned long long>(random()));
    return text;
}

void SendLoop(Clock::time_point start) {
    const std::string run = RunId();
    u64 seq = 0;
    auto wait = std::chrono::milliseconds(SEND_EVERY);
    for (;;) {
        std::this_thread::sleep_for(wait);
        Batch batch;
        {
            std::lock_guard lock(g_mutex);
            if (g_batch.puck.empty()) {
                wait = SEND_EVERY;
                continue;
            }
            batch = std::move(g_batch);
            g_batch = Batch{};
            g_batch.period = batch.period;
            g_batch.ticks = batch.ticks;
            g_batch.home_defends = batch.home_defends;
        }
        if (batch.goals.size() > 4) {
            batch.goals.erase(batch.goals.begin(), batch.goals.end() - 4);
        }
        const s64 now =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        const Json payload = {{"run", run},
                              {"seq", ++seq},
                              {"now", now},
                              {"period", batch.period},
                              {"ticks", batch.ticks},
                              {"homeDefends", batch.home_defends},
                              {"puck", batch.puck},
                              {"skaters", batch.skaters},
                              {"goals", batch.goals},
                              {"stats", batch.stats}};
        if (!Libraries::Np::NpHandler::GetInstance().SubmitCrossCreaseLive(payload.dump())) {
            wait = std::chrono::milliseconds(5000); // not signed in
            continue;
        }
        // The reply to the previous report decides the pace: twice a second while the server shows
        // this match, otherwise now and then (offline modes, an older server).
        switch (g_answer.load()) {
        case 2:
            wait = std::chrono::milliseconds(5000);
            break;
        case 3:
            wait = std::chrono::milliseconds(3000);
            break;
        case 4:
            wait = std::chrono::milliseconds(60000);
            break;
        default:
            wait = SEND_EVERY;
            break;
        }
    }
}

} // namespace

void OnReply(u8 error, const std::vector<u8>& body) {
    int answer = 4;
    if (error == 0) {
        try {
            const auto reply = Json::parse(body.begin(), body.end());
            answer = reply.value("live", false) ? 1 : (reply.value("busy", false) ? 3 : 2);
        } catch (...) {
            answer = 4;
        }
    }
    g_answer.store(answer);
    const bool live = answer == 1;
    if (g_logged_live.exchange(live) != live) {
        LOG_INFO(NpHandler, "CrossCrease live: {}",
                 live ? "reporting this match" : "not reporting (no online match)");
    }
}

void Start(u64 eboot_base) {
    if (eboot_base == 0 || g_started.exchange(true)) {
        return;
    }
    const Layout* layout = nullptr;
    for (const auto& l : LAYOUTS) {
        char text[11]{};
        if (l.check != 0 && ReadGuest(eboot_base + l.check, text, sizeof(text)) &&
            std::memcmp(text, "Game_Clock", sizeof(text)) == 0) {
            layout = &l;
        }
    }
    if (layout == nullptr) {
        return;
    }
    const auto start = Clock::now();
    std::thread(SampleLoop, eboot_base, layout, start).detach();
    std::thread(StatsLoop, eboot_base, layout, start).detach();
    std::thread(SendLoop, start).detach();
    LOG_INFO(NpHandler, "CrossCrease live: started (NHL 17 {})", layout->version);
}

} // namespace CrossCreaseLive
