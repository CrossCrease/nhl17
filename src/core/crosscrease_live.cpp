// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_live.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdint>
#include <cstdlib>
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
    u64 variable;   // vtable of a named game variable (see FindStats); 0: not known, scoreboard only
};
constexpr std::array<Layout, 2> LAYOUTS{{
    {"1.08", 0x33476eb, 0x4757a4c, 0x4757a70, 0x46acd70, 0x4787590, 0x472f2e0, 0x3e0a5f0,
     0x3ef9bf8, 0x3e0a348},
    {"1.00", 0x32acb0b, 0x46a7bac, 0x46a7bd0, 0x45fe890, 0x46d7540, 0x467f5f0, 0x3d64850,
     0x3e52d08, 0x3d645a8},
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

// Goals: when the game's own score (Team_Score, [home, away]) goes up, the goal is in the net the
// other team defends. Without the score (stats not found yet) a goal is the puck inside a net
// (behind a goal line at +-27.13 m, between the posts at +-0.915 m, less than the net's 1.12 m
// depth) while the clock runs, and the clock stops soon after.
constexpr float GOAL_LINE = 27.13f, NET_DEPTH = 1.12f, NET_HALF_WIDTH = 0.95f;
constexpr s64 GOAL_STOP_MS = 2000, GOAL_STILL_MS = 600;

// Team stats: the game keeps every team value as a named variable object: [vtable, name (char*),
// FNV-1 32-bit hash of the name (low half of the word), ..., value record header at word 12]. The
// value record (header + 0x20) holds the [home, away] int32 pair. The scoreboard also binds the
// names of the stats it shows to the same records (binding: [hash, vtable, value record, 1 << 32
// while live]); the live variable set is the one whose Team_Score record the scoreboard binds.
// Found by scanning the guest heap.
constexpr u64 HEAP_FROM = 0x7000000000, HEAP_TO = 0x7100000000;
constexpr size_t VAR_NAME = 1, VAR_HASH = 2, VAR_RECORD = 12; // words into a variable object
constexpr auto STATS_EVERY = std::chrono::milliseconds(250);
constexpr auto STATS_RETRY = std::chrono::seconds(10);
constexpr auto STATS_MORE = std::chrono::seconds(60); // look again for stats not bound yet
struct StatName {
    const char* key;
    const char* name;
};
// The score first: it picks the live set. Units as the game keeps them: attack, pim and ppMin in
// seconds. "breakaways" / "breakawayGoals": breakaway attempts and goals from them.
// "delayed": penalties called on the team and not yet whistled (a delayed penalty is on).
// "powerPlay": 1 while the team is on a power play.
// Not sent, used here: "periodOver" and "intermission" (single values) are 1 from the end of a period
// until the next one is set up, while the players stand frozen where play ended, so none are sent;
// "goaliePulled" is 1 while the team's goalie is pulled for an extra skater (his dot is left out);
// "attacksUp" is 1 for the team attacking the +z end this period (the other team defends it).
constexpr std::array<StatName, 21> STATS{{{"score", "Team_Score"},
                                          {"shots", "Team_TotalShots"},
                                          {"hits", "Team_Hits"},
                                          {"blocked", "Team_BlockedShots"},
                                          {"passes", "Team_PassAttempts"},
                                          {"passesDone", "Team_PassCompletions"},
                                          {"faceoffs", "Team_FaceoffsWon"},
                                          {"attack", "Team_TimeOfPosession"},
                                          {"pim", "Team_PenaltyMin"},
                                          {"ppGoals", "Team_PPGoals"},
                                          {"ppChances", "Team_PPChances"},
                                          {"shGoals", "Team_SHGoals"},
                                          {"delayed", "Team_DelayedPenaltiesWaiting"},
                                          {"ppMin", "Team_PPMin"},
                                          {"breakaways", "Team_BreakAwayAttempts"},
                                          {"breakawayGoals", "Team_BreakAwayGoals"},
                                          {"powerPlay", "Team_OnPowerPlay"},
                                          {"periodOver", "Game_IsPeriodOver"},
                                          {"intermission", "Game_IsIntermission"},
                                          {"goaliePulled", "Team_GoaliePulled"},
                                          {"attacksUp", "Team_AttacksUp"}}};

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
std::atomic<bool> g_intermission{false};
std::atomic<int> g_goalie_pulled{0}; // bit 0 home, bit 1 away
std::atomic<int> g_short_handed{0};  // bit 0 home, bit 1 away: the other team is on a power play
std::atomic<int> g_home_defends{0};  // +1: home defends the +z end, -1: the -z end, 0: not known
std::atomic<bool> g_score_known{false}; // goals come from the score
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
// Online, a player sent to the penalty box does not go there in the slots: his slot stays active,
// frozen to the decimetre where he was when the penalty was called, until the power play ends (then
// it jumps to the bench door and skates on). Offline he stands in the box (x about -14.2, left out as
// not Plausible). So while a team is short-handed, its skater who has stood still the longest is taken
// to be in the box, if he has not moved at all for a second of running clock, or for 3 s while a
// teammate is moving. At most one per team (a 5 on 3 still shows one frozen player).
// (Checked on 1.00: online match 2026-12-14, ANA minor, slot frozen at (-4.4, -5.4) for the whole
// power play.) When everybody stands still (faceoff line-up, pause, replay) nobody is left out.
struct SlotStill {
    int x = INT32_MIN, z = INT32_MIN;
    s32 ticks = -1; // clock when the position last changed
    std::chrono::steady_clock::time_point since{};
};
constexpr s32 BOX_STILL_TICKS = 30;              // 1 s of game clock
constexpr auto BOX_STILL_TIME = std::chrono::seconds(3);
constexpr auto TEAMMATE_MOVING = std::chrono::seconds(1);

bool ReadPlayers(u64 base, const Layout& l, s32 ticks, Json* home, Json* away, float* home_z,
                 float* away_z, int* home_n, int* away_n) {
    static SlotStill still[SLOT_COUNT];
    *home = Json::array();
    *away = Json::array();
    float sum[2]{};
    int count[2]{}, players[2]{};
    const int pulled = g_goalie_pulled.load();
    const int short_handed = g_short_handed.load();
    const auto now = std::chrono::steady_clock::now();
    struct Seen {
        int slot, team;
        float pos[3];
    };
    Seen seen[SLOT_COUNT];
    int seen_n = 0;
    bool moving[2]{};
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        const u64 at = base + l.slots + slot * SLOT_SIZE;
        s32 head[2]{};
        float pos[3]{};
        if (!ReadGuest(at - SLOT_ACTIVE, head, sizeof(head)) || !ReadGuest(at, pos, sizeof(pos))) {
            return false;
        }
        if (head[0] != 1 || (head[1] != 0 && head[1] != 1) || !Plausible(pos[0], pos[2])) {
            still[slot] = SlotStill{};
            continue;
        }
        const int team = head[1];
        SlotStill& st = still[slot];
        const int dx = Decimetres(pos[0]), dz = Decimetres(pos[2]);
        if (dx != st.x || dz != st.z || ticks > st.ticks + 30) { // moved, or a new period / game
            st.x = dx;
            st.z = dz;
            st.ticks = ticks;
            st.since = now;
        }
        if (slot % 7 != 0 && now - st.since < TEAMMATE_MOVING) {
            moving[team] = true;
        }
        seen[seen_n++] = Seen{slot, team, {pos[0], pos[1], pos[2]}};
    }
    int boxed[2]{-1, -1};
    for (int i = 0; i < seen_n; i++) {
        const int slot = seen[i].slot, team = seen[i].team;
        const SlotStill& st = still[slot];
        if (!(short_handed & (1 << team)) || slot % 7 == 0 ||
            !(st.ticks - ticks >= BOX_STILL_TICKS || (moving[team] && now - st.since >= BOX_STILL_TIME))) {
            continue;
        }
        if (boxed[team] < 0 || st.since < still[boxed[team]].since) {
            boxed[team] = slot;
        }
    }
    for (int i = 0; i < seen_n; i++) {
        const int slot = seen[i].slot, team = seen[i].team;
        const float* pos = seen[i].pos;
        if (players[team] >= 7 || slot == boxed[team]) {
            continue;
        }
        // A pulled goalie's slot keeps following him to the bench: leave him out meanwhile. The last
        // slot of a team is the extra attacker who comes on for him; it stays active, frozen where
        // he left the ice, after the goalie is back, so it counts only while the goalie is pulled.
        const bool goalie_pulled = (pulled & (1 << team)) != 0;
        if ((slot % 7 == 0 && goalie_pulled) || (slot % 7 == 6 && !goalie_pulled)) {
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
                        ReadPlayers(base, l, sample.ticks, &home, &away, &home_z, &away_z, &home_n, &away_n) &&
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
        if (const int defends = g_home_defends.load(); defends != 0) {
            home_defends = defends > 0 ? "+z" : "-z"; // as the game keeps it (Team_AttacksUp)
        } else if (dropped && home_n >= 3 && away_n >= 3) {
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
        if (!g_score_known.load() && ms - tick_ms < 1100 && depth > 0.0f && depth < NET_DEPTH &&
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

        if (g_intermission.load()) { // the players stand frozen where the period ended
            home = Json::array();
            away = Json::array();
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

// Value records of the team stats, 0 where none is found yet. The scoreboard's live bindings (flag
// word 1 << 32) name the score's record. Each stat is the game variable of that name nearest to the
// score's own variable object (one set of objects per match on 1.00; NHL 20 keeps two, one at
// zero). Without the variable vtable, or before the variables are found, a stat the scoreboard
// binds is taken from the binding (the record most bindings agree on).
void FindStats(u64 base, const Layout& l, std::array<u64, STATS.size()>* records) {
    const u64 binding = base + l.binding, variable = l.variable != 0 ? base + l.variable : 0;
    std::array<u32, STATS.size()> hashes{};
    for (size_t i = 0; i < STATS.size(); i++) {
        hashes[i] = Fnv1(STATS[i].name);
    }
    struct Candidate {
        u64 object, record;
    };
    std::array<std::vector<Candidate>, STATS.size()> candidates;
    std::array<std::vector<u64>, STATS.size()> bound;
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
                if (chunk[w] == binding) {
                    if (chunk[w + 2] != (1ull << 32) || chunk[w - 1] >> 32 != 0) {
                        continue;
                    }
                    const u32 hash = static_cast<u32>(chunk[w - 1]);
                    for (size_t k = 0; k < hashes.size(); k++) {
                        if (hash == hashes[k]) {
                            bound[k].push_back(chunk[w + 1]);
                        }
                    }
                    continue;
                }
                if (variable == 0 || chunk[w] != variable || w + VAR_RECORD >= words) {
                    continue;
                }
                const u32 hash = static_cast<u32>(chunk[w + VAR_HASH]);
                for (size_t k = 0; k < hashes.size(); k++) {
                    if (hash != hashes[k]) {
                        continue;
                    }
                    // The name itself, so another object that happens to hold the vtable and hash
                    // never counts.
                    const size_t length = std::strlen(STATS[k].name) + 1;
                    char name[64]{};
                    if (ReadGuest(chunk[w + VAR_NAME], name, length) &&
                        std::memcmp(name, STATS[k].name, length) == 0) {
                        candidates[k].push_back({part + w * 8, chunk[w + VAR_RECORD] + 0x20});
                    }
                }
            }
        }
    }
    const auto most_bound = [&bound](size_t k) {
        u64 best = 0;
        size_t best_count = 0;
        for (const u64 record : bound[k]) {
            const size_t n = std::count(bound[k].begin(), bound[k].end(), record);
            if (n > best_count) {
                best = record;
                best_count = n;
            }
        }
        return best;
    };
    const u64 score = most_bound(0);
    u64 anchor = 0;
    for (const Candidate& c : candidates[0]) {
        if (c.record == score) {
            anchor = c.object;
        }
    }
    for (size_t k = 0; k < STATS.size(); k++) {
        u64 best = 0, distance = ~0ull;
        if (anchor != 0) {
            for (const Candidate& c : candidates[k]) {
                const u64 d = c.object > anchor ? c.object - anchor : anchor - c.object;
                if (d < distance) {
                    best = c.record;
                    distance = d;
                }
            }
        }
        if (best == 0) {
            best = most_bound(k);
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
    u32 found_for = 0, score_for = 0;
    s32 score[2]{-1, -1};
    Clock::time_point next_scan = Clock::now();
    Json last;
    for (;;) {
        std::this_thread::sleep_for(STATS_EVERY);
        const u32 match = g_match.load();
        if (match == 0) {
            found_for = 0;
            records = {};
            last = Json();
            g_intermission.store(false);
            g_goalie_pulled.store(0);
            g_short_handed.store(0);
            g_home_defends.store(0);
            g_score_known.store(false);
            continue;
        }
        if (score_for != match) {
            score_for = match;
            score[0] = score[1] = -1;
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
        // The values the reader uses itself, not sent.
        bool between_periods = false;
        for (const char* key : {"periodOver", "intermission"}) {
            if (values.contains(key)) {
                between_periods = between_periods || values[key][0].get<s32>() != 0;
                values.erase(key);
            }
        }
        g_intermission.store(between_periods);
        int pulled = 0;
        if (values.contains("goaliePulled")) {
            const Json& v = values["goaliePulled"];
            pulled = (v[0].get<s32>() != 0 ? 1 : 0) | (v[1].get<s32>() != 0 ? 2 : 0);
            values.erase("goaliePulled");
        }
        g_goalie_pulled.store(pulled);
        int short_handed = 0;
        if (values.contains("powerPlay")) { // sent as well
            const Json& v = values["powerPlay"];
            short_handed = (v[1].get<s32>() != 0 ? 1 : 0) | (v[0].get<s32>() != 0 ? 2 : 0);
        }
        g_short_handed.store(short_handed);
        int defends = 0;
        if (values.contains("attacksUp")) {
            const Json& v = values["attacksUp"];
            const s32 home = v[0].get<s32>(), away = v[1].get<s32>();
            if ((home == 0 || home == 1) && home + away == 1) { // one team each way
                defends = home == 1 ? -1 : 1; // home attacks +z, so it defends -z
            }
            values.erase("attacksUp");
        }
        g_home_defends.store(defends);
        g_score_known.store(values.contains("score"));
        if (values.empty() || values == last) {
            continue;
        }
        last = values;
        const s64 ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        std::lock_guard lock(g_mutex);
        if (values.contains("score")) {
            const Json& now_score = values["score"];
            for (int side = 0; side < 2; side++) {
                const s32 value = now_score[side].get<s32>();
                const std::string& home_defends = g_batch.home_defends;
                if (score[side] >= 0 && value > score[side] && !home_defends.empty() &&
                    g_batch.period >= 0) {
                    // Home scores into the net away defends (the other end), away into home's.
                    const bool plus = (home_defends == "+z") == (side == 1);
                    g_batch.goals.push_back(
                        Json::array({ms, g_batch.period, g_batch.ticks, plus ? "+z" : "-z"}));
                    LOG_INFO(NpHandler, "CrossCrease live: goal for the {} team",
                             side == 0 ? "home" : "away");
                }
                score[side] = value;
            }
        }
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
    // CROSSCREASE_LIVE_DUMP=<file>: also write each report there (offline tests).
    std::FILE* dump = nullptr;
    if (const char* path = std::getenv("CROSSCREASE_LIVE_DUMP"); path != nullptr && *path) {
        dump = std::fopen(path, "ab");
    }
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
        if (dump != nullptr) { // test knob: every report as one JSON line, signed in or not
            const std::string line = payload.dump() + "\n";
            std::fwrite(line.data(), 1, line.size(), dump);
            std::fflush(dump);
        }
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
