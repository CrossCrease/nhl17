// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_live.h"

#include "core/desync.h"
#include <bit>
#include <xxhash.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <unordered_map>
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
    u64 check;     // the text "Game_Clock" (the executable is this version)
    u64 rink_half; // float 12.954: half the rink's width in metres
    u64 ticks;     // int32: clock ticks left in the period, 30 per displayed second
    u64 period;    // int32: period, counted from 0
    u64 puck;      // float X, Y, Z: puck position (metres)
    u64 slots;    // 14 players x 0x720: float X, Y, Z first; int32 active at -0x130, team at -0x12c
    u64 binding;  // vtable of the scoreboard's name -> value bindings
    u64 value;    // vtable of a value record (at record - 0x20)
    u64 variable; // vtable of a named game variable (see FindStats); 0: not known, scoreboard only
    u64 events;   // pointer to the game's event log (see ReadPenalties)
    u64 event_log; // vtable of that log
};
constexpr std::array<Layout, 2> LAYOUTS{{
    {"1.08", 0x33476eb, 0x4757a4c, 0x4757a70, 0x46acd70, 0x4787590, 0x472f2e0, 0x3e0a5f0, 0x3ef9bf8,
     0x3e0a348, 0x45a74b8, 0x3da4430},
    {"1.00", 0x32acb0b, 0x46a7bac, 0x46a7bd0, 0x45fe890, 0x46d7540, 0x467f5f0, 0x3d64850, 0x3e52d08,
     0x3d645a8, 0x44fd538, 0x3d003c0},
}};
std::atomic<const Layout*> capture_layout{nullptr};
Clock::time_point capture_start;
constexpr int SLOT_COUNT = 14;
constexpr u64 SLOT_SIZE = 0x720;
constexpr u64 SLOT_ACTIVE = 0x130; // before the position
constexpr u64 SLOT_TEAM = 0x12c;

constexpr auto SAMPLE_EVERY = std::chrono::milliseconds(16);
constexpr s64 STOPPED_MS =
    1500; // clock still this long: a stoppage (the next tick is a faceoff drop)
constexpr s64 STILL_FRAME_MS = 250;
constexpr s64 MIN_FRAME_MS = 30; // about 30 frames a second, as the website plays them back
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
constexpr auto NAMES_AGAIN = std::chrono::seconds(5); // players changed since the last search
struct StatName {
    const char* key;
    const char* name;
};
// The score first: it picks the live set. Units as the game keeps them: attack, pim and ppMin in
// seconds. "breakaways" / "breakawayGoals": breakaway attempts and goals from them.
// "delayed": penalties called on the team and not yet whistled (a delayed penalty is on).
// "powerPlay": 1 while the team is on a power play.
// "goaliePulled": 1 while the team's goalie is pulled for an extra skater (his dot is left out).
// "offside": 1 while the team is offside and the whistle waits; "offsides", "icings": whistles so
// far. Not sent, used here: "periodOver" and "intermission" (single values) are 1 from the end of a
// period until the next one is set up, while the players stand frozen where play ended, so none are
// sent; "attacksUp" is 1 for the team attacking the +z end this period (the other team defends it).
constexpr std::array<StatName, 24> STATS{{{"score", "Team_Score"},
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
                                          {"offside", "Team_IsOffside"},
                                          {"offsides", "Team_OffsideNum"},
                                          {"icings", "Team_IcingNum"},
                                          {"periodOver", "Game_IsPeriodOver"},
                                          {"intermission", "Game_IsIntermission"},
                                          {"goaliePulled", "Team_GoaliePulled"},
                                          {"attacksUp", "Team_AttacksUp"}}};

// Player variables, found with the team's: int32[81], index 0 unused, 1-40 home, 41-80 away.
constexpr s32 PLAYERS = 81;
constexpr s32 PLAYERS_PER_TEAM = 40;
using PlayerValues = std::array<s32, PLAYERS>;
constexpr std::array<const char*, 21> PLAYER_VARS{
    "Player_PenaltySecondsRemaining", // seconds of the game clock; 0 for everyone not in the box
    "Player_JerseyNum",
    "Player_GoalsScored",
    "Player_GoalsAssisted",
    "Player_LastName", // FNV-1 hash of the name; see FindNames
    "Player_SkaterIndex",
    "Player_GoalieIndex",
    "Player_PlayedSeconds",
    "Player_PenaltyMin",
    "Skater_Shots",
    "Skater_PlusMinus",
    "Skater_Hits",
    "Skater_BlockedShots",
    "Skater_Giveaways",
    "Skater_Takeaways",
    "Skater_FaceoffsWon",
    "Skater_FaceoffsTaken",
    "Skater_PassesCompleted",
    "Skater_PassesAttempted",
    "Goalie_ShotsAgainst",
    "Goalie_GoalsAgainst",
};
enum : size_t { PENALTY_SECONDS = STATS.size(), JERSEY, GOALS_SCORED, GOALS_ASSISTED, LAST_NAME,
                SKATER_INDEX, GOALIE_INDEX, PLAYED_SECONDS, PLAYER_PIM, FIRST_SKATER_STAT,
                FIRST_GOALIE_STAT = FIRST_SKATER_STAT + 10, TEAM_ABBR = FIRST_GOALIE_STAT + 2, VARS };
using Records = std::array<u64, VARS>;

// The game's event log: a list of everything that happened in the game, kept for its box score.
// Log: vtable, +0xb0 first event. Event: +8 next, +0x18 u16 type, +0x24 s16 period from 0, and the
// seconds left as the clock shows them. Read the way the box score screen reads it: a "penalty
// called" event holds the player, the infraction and the severity; if it says that its whistle
// comes later (a delayed penalty), the penalty counts from the next "penalty whistle" event and its
// clock. Player: team * 20 + slot; his index in the player variables is 1 + team * 40 + slot.
constexpr u64 LOG_FIRST = 0xb0;
constexpr u64 EVENT_NEXT = 8, EVENT_TYPE = 0x18, EVENT_PERIOD = 0x24;
constexpr u16 PENALTY_CALLED = 62, PENALTY_WHISTLE = 67;
constexpr u64 EVENT_CLOCK = 0x26; // int16
constexpr u64 PENALTY_DELAYED = 0x2e, PENALTY_PLAYER = 0x30, PENALTY_INFRACTION = 0x34,
              PENALTY_SEVERITY = 0x36; // 16 bits each

// What the game itself adds to a player's penalty minutes (1.00 0x39506, 1.08 0x39466).
constexpr s32 PenaltyMinutes(u32 severity) {
    switch (severity) {
    case 1: // minor
        return 2;
    case 2: // double minor
        return 4;
    case 4: // major
    case 8: // match penalty
        return 5;
    case 0x10: // misconducts
    case 0x20:
    case 0x40:
        return 10;
    default: // 0x80 penalty shot
        return 0;
    }
}
static_assert(PenaltyMinutes(1) == 2 && PenaltyMinutes(2) == 4 && PenaltyMinutes(4) == 5);
using EventClock = s16;
constexpr size_t EVENT_SIZE = 0x40, MAX_EVENTS = 20000, MAX_PENALTIES = 60;
constexpr int EVENT_PLAYERS = 20; // a team
constexpr s32 TICKS_PER_SECOND = 30;
// Names by the game's infraction number, worded as in the live rink standard.
constexpr std::array<const char*, 28> INFRACTIONS{nullptr,
                                                  "Abuse of official",
                                                  "Attempt to injure",
                                                  "Boarding",
                                                  "Charging",
                                                  "Checking from behind",
                                                  "Cross-checking",
                                                  "Delay of game",
                                                  "Diving",
                                                  "Elbowing",
                                                  "Fighting",
                                                  "Instigator",
                                                  "Game misconduct",
                                                  "Goaltender interference",
                                                  "High-sticking",
                                                  "Holding",
                                                  "Holding the stick",
                                                  "Hooking",
                                                  "Interference",
                                                  "Misconduct",
                                                  "Obstruction holding",
                                                  "Obstruction hooking",
                                                  "Obstruction tripping",
                                                  "Roughing",
                                                  "Slashing",
                                                  "Spearing",
                                                  "Tripping",
                                                  "Unsportsmanlike conduct"};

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
    std::vector<Json> box;
};

std::mutex g_mutex;
Batch g_batch;
Scoreboard g_score;
std::atomic<bool> g_started{false};
std::atomic<u32> g_match{0};
std::atomic_bool g_match_pacing{false};
std::atomic<int> g_overlay20{0}, g_overlay21{0};
std::atomic<bool> g_intermission{false};
std::atomic<int> g_goalie_pulled{0}; // bit 0 home, bit 1 away
std::atomic<int> g_short_handed{0};  // bit 0 home, bit 1 away: the other team is on a power play
std::atomic<int> g_boxed[2]{}; // home, away: players in the penalty box who leave their team short
Json g_scoring = Json::array();
Json g_penalties = Json::array();       // every penalty of this match (g_mutex)
std::atomic<u32> g_shown{0};            // counts how often the server started to show this match
std::atomic<int> g_home_defends{0};     // +1: home defends the +z end, -1: the -z end, 0: not known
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
// it jumps to the bench door and skates on). Offline he stands in the box (x about -14.2, left out
// as not Plausible). So of a team with players in the box (g_boxed; at least one while it is
// short-handed), that many skaters who have stood still the longest are taken to be in the box, if
// they have not moved at all for a second of running clock, or for 3 s while a teammate is moving.
// (Checked on 1.00: online match 2026-12-14, ANA minor, slot frozen at (-4.4, -5.4) for the whole
// power play.) When everybody stands still (faceoff line-up, pause, replay) nobody is left out.
struct SlotStill {
    int x = INT32_MIN, z = INT32_MIN;
    s32 ticks = -1; // clock when the position last changed
    std::chrono::steady_clock::time_point since{};
};
constexpr s32 BOX_STILL_TICKS = 30; // 1 s of game clock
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
    int in_the_box[2]{}; // skaters who stand in the penalty box themselves (offline)
    for (int slot = 0; slot < SLOT_COUNT; slot++) {
        const u64 at = base + l.slots + slot * SLOT_SIZE;
        s32 head[2]{};
        float pos[3]{};
        if (!ReadGuest(at - SLOT_ACTIVE, head, sizeof(head)) || !ReadGuest(at, pos, sizeof(pos))) {
            return false;
        }
        if (head[0] != 1 || (head[1] != 0 && head[1] != 1) || !Plausible(pos[0], pos[2])) {
            if (head[0] == 1 && (head[1] == 0 || head[1] == 1) && slot % 7 != 0 &&
                pos[0] < -13.5f) {
                in_the_box[head[1]]++;
            }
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
    std::vector<int> boxed[2]; // slots, longest still first
    for (int i = 0; i < seen_n; i++) {
        const int slot = seen[i].slot, team = seen[i].team;
        const SlotStill& st = still[slot];
        if (slot % 7 == 0 || !(st.ticks - ticks >= BOX_STILL_TICKS ||
                               (moving[team] && now - st.since >= BOX_STILL_TIME))) {
            continue;
        }
        boxed[team].push_back(slot);
    }
    for (int team = 0; team < 2; team++) {
        std::sort(boxed[team].begin(), boxed[team].end(),
                  [](int a, int b) { return still[a].since < still[b].since; });
        const int in_box = std::max(g_boxed[team].load(), (short_handed >> team) & 1);
        const int on_ice = std::clamp(in_box - in_the_box[team], 0, 2); // still among the dots
        boxed[team].resize(std::min<size_t>(boxed[team].size(), on_ice));
    }
    for (int i = 0; i < seen_n; i++) {
        const int slot = seen[i].slot, team = seen[i].team;
        const float* pos = seen[i].pos;
        if (players[team] >= 7 || std::count(boxed[team].begin(), boxed[team].end(), slot) != 0) {
            continue;
        }
        // A pulled goalie's slot keeps following him to the bench: leave him out meanwhile. The
        // last slot of a team is the extra attacker who comes on for him; it stays active, frozen
        // where he left the ice, after the goalie is back, so it counts only while the goalie is
        // pulled.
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
        const bool ok =
            ReadSample(base, l, &sample) &&
            ReadPlayers(base, l, sample.ticks, &home, &away, &home_z, &away_z, &home_n, &away_n) &&
            home.size() >= 6 && away.size() >= 6; // a match: three players a side
        if (!ok) {
            if (in_match) {
                in_match = false;
                CrossCrease::Desync::clock_key.store(0);
                g_match.store(0);
                std::lock_guard lock(g_mutex);
                g_batch = Batch{};
                g_score = {};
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
        if (CrossCrease::Desync::armed.load(std::memory_order_relaxed)) {
            const u64 key = (u64{matches} << 32) | (static_cast<u64>(sample.period) << 24) |
                            static_cast<u32>(sample.ticks);
            static unsigned samples = 0;
            if (CrossCrease::Desync::clock_key.exchange(key) != key && samples < 4096) {
                ++samples;
                LOG_WARNING(Core, "CCD1 C {} {} {} {} {} {}", ms, matches, sample.period,
                            sample.ticks, Decimetres(sample.puck_x), Decimetres(sample.puck_z));
            }
        }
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
            LOG_INFO(NpHandler, "CrossCrease live: goal in the {} net", net_end > 0 ? "+z" : "-z");
        }
        if (net_ms >= 0 && ms - net_ms > GOAL_STOP_MS + 1100) {
            net_ms = -1;
        }

        if (g_intermission.load()) { // the players stand frozen where the period ended
            home = Json::array();
            away = Json::array();
        }
        Json frame = Json::array(
            {sample.ticks, Decimetres(sample.puck_x), Decimetres(sample.puck_z), home, away});
        const bool moved = frame != last_frame;
        std::lock_guard lock(g_mutex);
        g_batch.period = sample.period;
        g_score.period = sample.period;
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
        g_batch.puck.push_back(
            Json::array({ms, sample.ticks, Decimetres(sample.puck_x), Decimetres(sample.puck_z)}));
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

const char* VarName(size_t index) {
    if (index == TEAM_ABBR) {
        return "Team_AbbrName";
    }
    return index < STATS.size() ? STATS[index].name : PLAYER_VARS[index - STATS.size()];
}

// Calls use(address, words, count) for every readable piece of the guest heap.
template <typename Use>
void ScanHeap(Use&& use) {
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
            if (ReadGuest(part, chunk.data(), words * 8)) {
                use(part, chunk.data(), words);
            }
        }
    }
}

// Value records of the team stats, 0 where none is found yet. The scoreboard's live bindings (flag
// word 1 << 32) name the score's record. Each stat is the game variable of that name nearest to the
// score's own variable object (one set of objects per match on 1.00; NHL 20 keeps two, one at
// zero). Without the variable vtable, or before the variables are found, a stat the scoreboard
// binds is taken from the binding (the record most bindings agree on).
void FindStats(u64 base, const Layout& l, Records* records) {
    const u64 binding = base + l.binding, variable = l.variable != 0 ? base + l.variable : 0;
    std::array<u32, VARS> hashes{};
    for (size_t i = 0; i < VARS; i++) {
        hashes[i] = Fnv1(VarName(i));
    }
    struct Candidate {
        u64 object, record;
    };
    std::array<std::vector<Candidate>, VARS> candidates;
    std::array<std::vector<u64>, VARS> bound;
    constexpr char style[] = "Tweak_GameStyleTweakSetting";
    const auto style_hash = Fnv1(style);
    const bool diagnostic = CrossCrease::Desync::armed.load();
    u32 styles = 0;
    ScanHeap([&](u64 part, const u64* chunk, size_t words) {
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
            if (diagnostic && hash == style_hash) {
                char name[sizeof(style)]{};
                u64 head{};
                s32 value{};
                const auto record = chunk[w + VAR_RECORD];
                if (ReadGuest(chunk[w + VAR_NAME], name, sizeof(name)) &&
                    !std::memcmp(name, style, sizeof(name)) && ReadGuest(record, &head, 8) &&
                    head == base + l.value && ReadGuest(record + 0x20, &value, 4) &&
                    value >= 0 && value <= 7) styles |= 1u << value;
            }
            for (size_t k = 0; k < hashes.size(); k++) {
                if (hash != hashes[k]) {
                    continue;
                }
                // The name itself, so another object that happens to hold the vtable and hash
                // never counts.
                const size_t length = std::strlen(VarName(k)) + 1;
                char name[64]{};
                if (ReadGuest(chunk[w + VAR_NAME], name, length) &&
                    std::memcmp(name, VarName(k), length) == 0) {
                    candidates[k].push_back({part + w * 8, chunk[w + VAR_RECORD] + 0x20});
                }
            }
        }
    });
    if (diagnostic && styles) {
        LOG_WARNING(Core, "CCD1 T {} {}", g_match.load(), styles);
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
    for (size_t k = 0; k < VARS; k++) {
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
        if (best == 0 && k < STATS.size()) {
            best = most_bound(k);
        }
        if (best != 0) {
            (*records)[k] = best;
        }
    }
}

// The current values of the found records; false when a record is gone (then look again).
bool ReadStats(u64 base, const Layout& l, const Records& records, Json* values) {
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

template <size_t N>
bool ReadPlayerValues(u64 base, const Layout& l, u64 record, std::array<s32, N>* values) {
    u64 head = 0;
    return record != 0 && ReadGuest(record - 0x20, &head, 8) && head == base + l.value &&
           ReadGuest(record, values->data(), sizeof(*values));
}

struct IndividualStats {
    PlayerValues skater{}, goalie{}, played{}, pim{};
    std::array<std::array<s32, 71>, 10> skaters{};
    std::array<std::array<s32, 11>, 2> goalies{};
    bool has_skaters = false, has_goalies = false;

    void Read(u64 base, const Layout& l, const Records& records) {
        const auto read = [&](size_t key, auto& data) {
            return ReadPlayerValues(base, l, records[key], &data);
        };
        if (!read(PLAYED_SECONDS, played) || !read(PLAYER_PIM, pim)) {
            return;
        }
        has_skaters = read(SKATER_INDEX, skater);
        for (size_t j = 0; j < skaters.size(); ++j) {
            has_skaters = has_skaters && read(FIRST_SKATER_STAT + j, skaters[j]);
        }
        has_goalies = read(GOALIE_INDEX, goalie);
        for (size_t j = 0; j < goalies.size(); ++j) {
            has_goalies = has_goalies && read(FIRST_GOALIE_STAT + j, goalies[j]);
        }
    }

    Json Row(s32 i) const {
        if (played[i] < 0 || played[i] > 86400 || pim[i] < 0 || pim[i] > 999) {
            return {};
        }
        const s32 team = (i - 1) / PLAYERS_PER_TEAM;
        Json row = Json::array({played[i], pim[i]});
        if (has_skaters && skater[i] >= team * 35 && skater[i] < (team + 1) * 35) {
            const size_t j = skater[i] + 1;
            for (const auto& column : skaters) {
                const s32 v = column[j];
                if (v < (row.size() == 3 ? -99 : 0) || v > 9999) {
                    return {};
                }
                row.push_back(v);
            }
            if (row[8] > row[9] || row[10] > row[11] || row[3] > 99) {
                return {};
            }
        } else if (has_goalies && goalie[i] >= team * 5 && goalie[i] < (team + 1) * 5) {
            const size_t j = goalie[i] + 1;
            const s32 shots = goalies[0][j], goals = goalies[1][j];
            if (shots > 9999 || goals < 0 || goals > shots || (!played[i] && !shots)) {
                return {};
            }
            row.push_back(shots);
            row.push_back(goals);
        } else {
            return {};
        }
        return row;
    }
};

// The players' last names, by their hash. The game keeps every text it hashed in nodes on its heap:
// [hash (its upper half may hold anything), char* text]. A text counts only if it gives the hash
// again.
using Names = std::unordered_map<u32, std::string>;

// Team_AbbrName stores a pair of FNV-1 hashes in score order. Restrict Discord
// to short uppercase codes, without copying arbitrary names from guest memory.
std::string TeamCode(u32 hash) {
    static const Names codes = [] {
        Names table;
        char code[4]{};
        for (code[0] = 'A'; code[0] <= 'Z'; ++code[0]) {
            for (code[1] = 'A'; code[1] <= 'Z'; ++code[1]) {
                code[2] = 0;
                table.emplace(Fnv1(code), code);
                for (code[2] = 'A'; code[2] <= 'Z'; ++code[2]) {
                    table.emplace(Fnv1(code), code);
                }
            }
        }
        return table;
    }();
    const auto it = codes.find(hash);
    return it == codes.end() ? std::string{} : it->second;
}

std::array<u32, 2> ReadTeams(u64 base, const Layout& l, u64 record) {
    u64 head = 0;
    std::array<u32, 2> pair{};
    if (record && ReadGuest(record - 0x20, &head, 8) && head == base + l.value &&
        ReadGuest(record, pair.data(), sizeof(pair))) {
        return pair;
    }
    return {};
}
void FindNames(const PlayerValues& hashes, Names* names) {
    std::vector<bool> wanted(1 << 16); // by the low half of the hash: most words fail here
    bool any = false;
    for (const s32 value : hashes) {
        const u32 hash = static_cast<u32>(value);
        if (hash != 0 && !names->contains(hash)) {
            wanted[hash & 0xffff] = any = true;
        }
    }
    if (!any) {
        return;
    }
    ScanHeap([&](u64, const u64* chunk, size_t words) {
        for (size_t w = 0; w + 1 < words; w++) {
            if (!wanted[chunk[w] & 0xffff] || chunk[w + 1] < HEAP_FROM >> 8 ||
                chunk[w + 1] >= HEAP_TO) {
                continue;
            }
            const u32 hash = static_cast<u32>(chunk[w]);
            if (hash == 0 || names->contains(hash) ||
                std::find(hashes.begin(), hashes.end(), static_cast<s32>(hash)) == hashes.end()) {
                continue;
            }
            char text[32]{};
            if (ReadGuest(chunk[w + 1], text, sizeof(text) - 1) && text[0] != 0 &&
                Fnv1(text) == hash) {
                names->emplace(hash, text);
            }
        }
    });
}

struct Penalty {
    s64 ms; // when this reader first saw it given
    s32 period, ticks, team, player, minutes;
    const char* reason;
};

// Every penalty given so far, from the event log; false when the log cannot be read.
bool ReadPenalties(u64 base, const Layout& l, s64 ms, std::vector<Penalty>* penalties) {
    u64 log = 0, head = 0, at = 0;
    if (l.events == 0 || !ReadGuest(base + l.events, &log, 8) || log == 0 ||
        !ReadGuest(log, &head, 8) || head != base + l.event_log ||
        !ReadGuest(log + LOG_FIRST, &at, 8)) {
        return false;
    }
    std::vector<Penalty> given, waiting; // waiting: called, not whistled yet
    for (size_t n = 0; at != 0 && n < MAX_EVENTS && given.size() < MAX_PENALTIES; n++) {
        std::array<u8, EVENT_SIZE> event{};
        if (!ReadGuest(at, event.data(), event.size())) {
            return false;
        }
        const auto get = [&]<typename T>(size_t offset, T) {
            T value;
            std::memcpy(&value, event.data() + offset, sizeof(T));
            return value;
        };
        at = get(EVENT_NEXT, u64{});
        const u16 type = get(EVENT_TYPE, u16{});
        if (type != PENALTY_CALLED && type != PENALTY_WHISTLE) {
            continue;
        }
        const s32 period = get(EVENT_PERIOD, s16{}), seconds = get(EVENT_CLOCK, EventClock{});
        if (period < 0 || period > 9 || seconds < 0 || seconds > 7200) {
            continue;
        }
        if (type == PENALTY_WHISTLE) {
            for (Penalty& penalty : waiting) {
                penalty.period = period;
                penalty.ticks = seconds * TICKS_PER_SECOND;
                given.push_back(penalty);
            }
            waiting.clear();
            continue;
        }
        const s32 player = get(PENALTY_PLAYER, u16{});
        const u32 infraction = get(PENALTY_INFRACTION, u16{});
        const u32 severity = get(PENALTY_SEVERITY, u16{});
        if (player >= 2 * EVENT_PLAYERS) {
            continue;
        }
        const s32 minutes = PenaltyMinutes(severity);
        const s32 team = player / EVENT_PLAYERS;
        (get(PENALTY_DELAYED, u16{}) != 0 ? waiting : given)
            .push_back({ms, period, seconds * TICKS_PER_SECOND, team,
                        1 + team * PLAYERS_PER_TEAM + player % EVENT_PLAYERS, minutes,
                        infraction < INFRACTIONS.size() ? INFRACTIONS[infraction] : nullptr});
    }
    for (Penalty& penalty : given) {
        for (const Penalty& old : *penalties) {
            // The log moves its entries in memory, so they are told apart by what they say.
            if (old.period == penalty.period && old.ticks == penalty.ticks &&
                old.player == penalty.player && old.reason == penalty.reason) {
                penalty.ms = old.ms;
            }
        }
    }
    *penalties = std::move(given);
    return true;
}

// A goal on the power play ends the minor penalty with the least time left, but the game's timer of
// that player keeps running to the end. Takes him out of the timers. Kept by StatsLoop for as long
// as it runs: the cutscene after the goal can look like the end of the match.
struct Freed {
    s32 goals[2]{-1, -1};                // power-play goals of home, away
    std::array<s32, PLAYERS> released{}; // the timer of a player who is out already, 0: none

    void Apply(const Json& values, const std::vector<Penalty>& penalties, PlayerValues* seconds) {
        const auto minor = [&](s32 player) {
            const auto last = std::find_if(penalties.rbegin(), penalties.rend(),
                                           [&](const Penalty& p) { return p.player == player; });
            return last == penalties.rend() || last->minutes == 2 || last->minutes == 4;
        };
        for (s32 player = 1; player < PLAYERS; player++) {
            const s32 left = (*seconds)[player];
            // Over, or a new penalty.
            released[player] = released[player] > 0 && left <= released[player] + 1 ? left : 0;
        }
        for (s32 team = 0; team < 2 && values.contains("ppGoals"); team++) {
            const s32 now = values["ppGoals"][1 - team].get<s32>();
            if (goals[1 - team] >= 0 && now > goals[1 - team]) {
                s32 first = 0;
                for (s32 i = 1; i <= PLAYERS_PER_TEAM; i++) {
                    const s32 player = team * PLAYERS_PER_TEAM + i, left = (*seconds)[player];
                    if (left > 0 && left <= 120 && released[player] == 0 && minor(player) &&
                        (first == 0 || left < (*seconds)[first])) {
                        first = player;
                    }
                }
                if (first != 0) {
                    released[first] = (*seconds)[first];
                }
            }
            goals[1 - team] = now;
        }
        for (s32 player = 1; player < PLAYERS; player++) {
            if (released[player] > 0) {
                (*seconds)[player] = 0;
            }
        }
    }
};

// Penalties and the penalty box, for StatsLoop.
struct PenaltyReader {
    std::vector<Penalty> penalties;
    Names names;
    PlayerValues looked_up{}; // the hashes FindNames has searched for
    Clock::time_point next_names{}, next_change{};
    std::vector<std::array<s32, 3>> box; // [team, number, seconds left] as last reported
    s32 box_period = -1, box_ticks = 0;
    bool box_known = false;

    void Read(u64 base, const Layout& l, const Records& records, const Json& values, Freed* freed,
              s64 ms) {
        PlayerValues seconds{}, numbers{}, hashes{};
        const bool have_numbers = ReadPlayerValues(base, l, records[JERSEY], &numbers);
        const bool have_names = ReadPlayerValues(base, l, records[LAST_NAME], &hashes);
        const bool loaded = // zeros until the match has its players
            std::any_of(hashes.begin(), hashes.end(), [](s32 hash) { return hash != 0; });
        // At the start of a match the variable can still hold the players of the match before.
        const bool changed = hashes != looked_up;
        if (have_names && loaded && Clock::now() >= (changed ? next_change : next_names)) {
            // The whole list whenever the players change, and again when a penalized player's name is
            // missing or none was found.
            const auto known = [&](s32 hash) { return names.contains(static_cast<u32>(hash)); };
            const bool none = std::none_of(hashes.begin(), hashes.end(), known);
            const bool missing =
                std::any_of(penalties.begin(), penalties.end(),
                            [&](const Penalty& p) { return !known(hashes[p.player]); });
            if (changed || none || missing) {
                looked_up = hashes;
                FindNames(hashes, &names);
                next_names = Clock::now() + STATS_MORE;
                next_change = Clock::now() + NAMES_AGAIN;
            }
        }
        const auto number = [&](s32 player) { return std::clamp(numbers[player], 0, 99); };
        Json list = Json::array();
        if (have_numbers && ReadPenalties(base, l, ms, &penalties)) {
            for (const Penalty& p : penalties) {
                Json name, reason;
                if (const auto found = names.find(static_cast<u32>(hashes[p.player]));
                    have_names && found != names.end()) {
                    name = found->second;
                }
                if (p.reason != nullptr) {
                    reason = p.reason;
                }
                list.push_back(Json::array(
                    {p.ms, p.period, p.ticks, p.team, number(p.player), name, reason, p.minutes}));
            }
        }
        std::vector<std::array<s32, 3>> now;
        const bool have_box =
            have_numbers && ReadPlayerValues(base, l, records[PENALTY_SECONDS], &seconds);
        if (have_box) {
            freed->Apply(values, penalties, &seconds);
        }
        for (int player = 1; have_box && player < PLAYERS; player++) {
            if (seconds[player] > 0 && seconds[player] <= 1800 && now.size() < 8) {
                now.push_back({player > PLAYERS_PER_TEAM ? 1 : 0, number(player), seconds[player]});
            }
        }
        int boxed[2]{};
        for (const auto& entry : now) {
            boxed[entry[0]] += entry[2] <= 300 ? 1 : 0; // a misconduct (10:00) costs no skater
        }
        g_boxed[0].store(boxed[0]);
        g_boxed[1].store(boxed[1]);
        Json scoring = Json::array();
        PlayerValues goals{}, assists{};
        if (have_numbers && values.contains("score") &&
            ReadPlayerValues(base, l, records[GOALS_SCORED], &goals) &&
            ReadPlayerValues(base, l, records[GOALS_ASSISTED], &assists)) {
            IndividualStats individual;
            individual.Read(base, l, records);
            s32 totals[2]{}, helpers[2]{};
            for (s32 i = 1; i < PLAYERS; ++i) {
                if (goals[i] < 0 || goals[i] > 99 || assists[i] < 0 || assists[i] > 99) {
                    scoring.clear();
                    break;
                }
                Json detail = individual.Row(i);
                if (!goals[i] && !assists[i] && detail.empty()) {
                    continue;
                }
                const s32 team = (i - 1) / PLAYERS_PER_TEAM;
                totals[team] += goals[i];
                helpers[team] += assists[i];
                Json name;
                if (const auto found = names.find(static_cast<u32>(hashes[i]));
                    have_names && found != names.end()) {
                    name = found->second;
                }
                scoring.push_back(Json::array({team, i - team * PLAYERS_PER_TEAM, number(i), name,
                                               goals[i], assists[i]}));
                if (!detail.empty()) {
                    scoring.back().push_back(std::move(detail));
                }
            }
            for (int team = 0; team < 2; ++team) {
                if (totals[team] != values["score"][team] || helpers[team] > 2 * totals[team]) {
                    scoring.clear();
                }
            }
        }
        std::lock_guard lock(g_mutex);
        g_scoring = std::move(scoring);
        if (list.size() > g_penalties.size()) {
            LOG_INFO(NpHandler, "CrossCrease live: {} penalties so far", list.size());
        }
        g_penalties = std::move(list);
        if (!have_box || g_batch.period < 0) {
            return;
        }
        // Between changes the viewer counts down with the game clock: a new entry only when
        // somebody comes or goes, in a new period, or when the game's timer is more than a second
        // off that.
        const s32 ran = (box_ticks - g_batch.ticks) / TICKS_PER_SECOND;
        bool same = box_known && box_period == g_batch.period && now.size() == box.size();
        for (size_t i = 0; same && i < now.size(); i++) {
            same = now[i][0] == box[i][0] && now[i][1] == box[i][1] &&
                   std::abs(now[i][2] - (box[i][2] - ran)) <= 1;
        }
        if (same) {
            return;
        }
        box_known = true;
        box = now;
        box_period = g_batch.period;
        box_ticks = g_batch.ticks;
        g_batch.box.push_back(Json::array({ms, box_ticks, Json(now)}));
        if (g_batch.box.size() > 20) {
            g_batch.box.erase(g_batch.box.begin());
        }
    }
};

void StatsLoop(u64 base, const Layout* layout, Clock::time_point start) {
    const Layout& l = *layout;
    Records records{};
    PenaltyReader penalties;
    Freed freed;
    u32 shown = 0;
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
            penalties = {};
            g_boxed[0].store(0);
            g_boxed[1].store(0);
            {
                std::lock_guard lock(g_mutex);
                g_scoring = Json::array();
                g_penalties = Json::array();
            }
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
                penalties = {};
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
                defends = home == 1 ? -1 : 1;                   // home attacks +z, so it defends -z
            }
            values.erase("attacksUp");
        }
        g_home_defends.store(defends);
        g_score_known.store(values.contains("score"));
        const s64 ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(Clock::now() - start).count();
        if (const u32 now_shown = g_shown.load(); now_shown != shown) {
            // The server dropped what came before it showed this match: say everything again.
            shown = now_shown;
            last = Json();
            penalties.box_known = false;
        }
        penalties.Read(base, l, records, values, &freed, ms);
        if (values.empty() || values == last) {
            continue;
        }
        last = values;
        std::lock_guard lock(g_mutex);
        if (values.contains("score")) {
            const Json& now_score = values["score"];
            if (match == g_match.load()) {
                g_score.home = now_score[0].get<s32>();
                g_score.away = now_score[1].get<s32>();
                const auto teams = ReadTeams(base, l, records[TEAM_ABBR]);
                g_score.home_code = TeamCode(teams[0]);
                g_score.away_code = TeamCode(teams[1]);
            }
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
        Json penalties, scoring;
        {
            std::lock_guard lock(g_mutex);
            if (g_batch.puck.empty()) {
                wait = SEND_EVERY;
                continue;
            }
            penalties = g_penalties;
            scoring = g_scoring;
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
        const Json payload = {{"run", run},           {"seq", ++seq},
                              {"now", now},           {"period", batch.period},
                              {"ticks", batch.ticks}, {"homeDefends", batch.home_defends},
                              {"puck", batch.puck},   {"skaters", batch.skaters},
                              {"goals", batch.goals}, {"stats", batch.stats},
                              {"scoring", scoring},
                              {"goalieFirst", true},  {"penalties", penalties},
                              {"box", batch.box}};
        // Texts come from the game's memory: anything that is not UTF-8 is replaced, never thrown.
        const std::string text = payload.dump(-1, ' ', false, Json::error_handler_t::replace);
        if (dump != nullptr) { // test knob: every report as one JSON line, signed in or not
            const std::string line = text + "\n";
            std::fwrite(line.data(), 1, line.size(), dump);
            std::fflush(dump);
        }
        if (!Libraries::Np::NpHandler::GetInstance().SubmitCrossCreaseLive(text)) {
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

bool CopyGuestData(const void* data, char* destination, u64 size) {
    return ReadGuest(reinterpret_cast<u64>(data), destination, size);
}

// The game probes these archives separately, then holds both from the
// arena load through replays until match exit. Player data can outlive that exit.
void MatchFileChanged(std::string_view path, bool opened) {
    if (!g_match_pacing.load()) {
        return;
    }
    if (path == "/app0/databigs/overlays_20.big") {
        g_overlay20.fetch_add(opened ? 1 : -1);
    } else if (path == "/app0/databigs/overlays_21.big") {
        g_overlay21.fetch_add(opened ? 1 : -1);
    }
}

bool MatchPresentationActive() {
    return g_overlay20.load() > 0 && g_overlay21.load() > 0;
}

Scoreboard CurrentScore() {
    std::lock_guard lock(g_mutex);
    return g_match.load() ? g_score : Scoreboard{};
}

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
        if (live) {
            g_shown.fetch_add(1);
        }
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
    if (layout == &LAYOUTS[1]) {
        capture_start = start;
        capture_layout.store(layout);
        CrossCrease::Desync::base.store(eboot_base);
    }
    const auto* setting = std::getenv("CROSSCREASE_MATCH_60");
    g_match_pacing.store(!setting || std::string_view{setting} != "0");
    std::thread(SampleLoop, eboot_base, layout, start).detach();
    std::thread(StatsLoop, eboot_base, layout, start).detach();
    std::thread(SendLoop, start).detach();
    LOG_INFO(NpHandler, "CrossCrease live: started (NHL 17 {})", layout->version);
}

} // namespace CrossCreaseLive

namespace CrossCrease::Desync {
using namespace CrossCreaseLive;

static std::atomic<u32> frame_number{0};

static s64 Micros() {
    return std::chrono::duration_cast<std::chrono::microseconds>(Clock::now() - capture_start).count();
}

void Datagram(char direction, const void* data, size_t size) {
    static std::atomic<u32> packets{0};
    const auto frame = frame_number.load(std::memory_order_relaxed);
    if (!frame || frame > 7200 || !clock_key.load() || !data || size < 8 || size > 65535 ||
        packets.fetch_add(1, std::memory_order_relaxed) >= 12288) {
        return;
    }
    LOG_WARNING(Core, "CCD2 N {} {} {} {} {:016x}", Micros(), frame, direction, size,
                XXH3_64bits(data, size));
}

struct SyncRecord {
    u8 packet;
    u8 reserved[3];
    u32 checksum;
    u32 timer;
};
static_assert(sizeof(SyncRecord) == 12);

template <typename T>
static bool ReadField(u64 object, u64 offset, T& value) {
    return object && ReadGuest(object + offset, &value, sizeof(value));
}

// Only the SimThread fallback path supplies numeric SIMD operands. Keep logging
// and formatting off that thread and bound the work on each display frame.
struct DropCall {
    u32 site, control, ticks;
    u32 in[4], out[4];
};
constexpr u32 DropCapacity = 32768;
struct Projection {
    u32 ordinal, slot;
    s32 multiplier;
    u32 target[3], origin[3], motion[3];
};

struct GoalSource {
    u32 index;
    std::array<u32, 3> position, motion;
    // Two orientation fields, movement heading (radians), speed.
    std::array<u32, 4> direction{};
    bool has_direction{};
    bool operator==(const GoalSource&) const = default;
};

struct GoalEvent {
    u32 ordinal, site, previous, previous_site, ticks, counter, countdown;
    std::array<GoalSource, 2> sources;
};

struct Movement {
    u32 site, ordinal, tick, countdown;
    std::array<u32, 3> position, motion, destination, value, operand;
    u32 heading, speed;
};

struct DropWindow {
    std::array<std::array<Movement, 512>, 2> moves{};
    std::array<u32, 2> count{};
    bool writes_logged{};
    std::array<GoalEvent, 1024> changes;
    u32 change_count{}, changes_written{}, skipped{}, last_sample{}, last_site{};
    std::array<Projection, 8192> projections;
    u32 captured{}, written{};
    std::array<DropCall, DropCapacity> calls;
    u32 total{}, match{}, attempt{}, frame{}, emitted{};
};
static std::mutex drop_mutex;
static std::atomic<bool> recording{false};
static std::array<DropWindow, 2> drops{};
static u32 frozen{};

#if defined(_WIN32)
static std::atomic<u32> heading_attempt{};

static void SetHeadingWindow(u32 attempt) {
    if (heading_attempt.exchange(attempt) != attempt) {
        Core::SetHeadingCapture(attempt != 0);
    }
}

// The 1.00 sender stores a 12-byte record without a position history. Take
// the checksum inputs on the same thread immediately before publishing it.
static bool Position(u64 entity, std::array<u32, 3>& xyz) {
    u64 state{};
    return ReadField(entity, 0x30, state) && ReadField(state, 0x30, xyz);
}

static void Native(const CONTEXT& c, u32 site, u64 image) {
    static std::mutex mutex;
    std::lock_guard lock{mutex};
    static u32 sent{}, failures{}, attempt{}, last_match{}, previous{};
    const auto match = g_match.load();
    const auto frame = frame_number.load();
    u32 ticks{};
    if (!match || !frame || frame > 7200 || !ReadField(image, 0x46a7bd0, ticks)) return;
    if (site == 0x183cae) {
        static u32 resets{};
        u64 setting{};
        s32 limit{};
        if (resets < 32 && c.R12 == image + 0x4528ce8 &&
            ReadField(c.R12, 0x48, setting) && ReadField(setting, 0x34, limit) && limit > 0) {
            ++resets;
            LOG_WARNING(Core, "CCD3 R {} {} {} {} {}", frame, match, ticks,
                        static_cast<u32>(c.Rax), limit);
        }
        return;
    }
    if (site != 0x1a221b) {
        SyncRecord a{}, b{};
        if (failures >= 32 || c.R15 >= 3 * 1280 ||
            !ReadField(c.R11, 0, a) || !ReadField(c.Rcx, 8 + c.R15 * 4, b)) return;
        const u32 reason = site == 0x1a1f74 ? 2 : site == 0x1a1f8c ? 3 : 4;
        LOG_WARNING(Core, "CCD3 E {} {} {} 0 {} {} {} {:08x} {} {} {:08x} {}",
                    frame, match, ++failures, ticks, reason, a.packet, a.checksum,
                    a.timer, b.packet, b.checksum, b.timer);
        return;
    }
    const auto index = static_cast<u32>(c.Rax);
    SyncRecord record{};
    if (sent >= 512 || index >= 1280 ||
        !ReadField(c.R12, 0x10 + index * sizeof(record), record)) return;
    if (match != last_match) {
        last_match = match;
        attempt = 1;
    } else if (index <= previous) {
        ++attempt;
    }
    previous = index;
    ++sent;
    u32 countdown{};
    u64 puck{};
    std::array<u64, 40> entities{};
    std::array<std::array<u32, 3>, 41> xyz{};
    bool ok = ReadField(image, 0x45fe888, countdown) && ReadField(image, 0x4642560, puck) &&
              Position(puck, xyz[0]) && ReadField(image, 0x4642750, entities);
    for (size_t i = 0; ok && i < entities.size(); ++i) ok = Position(entities[i], xyz[i + 1]);
    std::string hex;
    if (ok) {
        for (const auto& v : xyz) {
            fmt::format_to(std::back_inserter(hex), "{:08x}{:08x}{:08x}", v[0], v[1], v[2]);
        }
    } else {
        hex = "-";
    }
    LOG_WARNING(Core, "CCD3 S {} {} {} {} {} {} {:08x} {} {:08x} {}", frame, match, attempt,
                ticks, index, record.packet, record.checksum, record.timer, countdown, hex);
}

static bool IsDestination(u32 site) {
    return site < 0x1ca000 || (site >= 0x210000 && site < 0x220000) || site >= 0x4f9200;
}

void RecordHeading(const void* context, u32 site) {
    const auto& c = *static_cast<const CONTEXT*>(context);
    const auto image = base.load();
    if (site < 0x1b0000) {
        Native(c, site, image);
        return;
    }
    if (!recording.load()) return;
    std::lock_guard lock{drop_mutex};
    if (!recording.load() || frozen >= drops.size()) return;
    auto& w = drops[frozen];
    const bool target = IsDestination(site);
    const auto owner = site >= 0x4f9200 ? c.R14 : site == 0x1c5dd4 ? c.Rdi : site == 0x213955 ? c.Rbx :
                       site >= 0x213f23 ? c.R12 : c.R13;
    for (u32 side = 0; side < 2; ++side) {
        u64 team{}, player{}, state{};
        if (!ReadField(image, 0x4642740 + side * 8, team) || !ReadField(team, 0x288, player) ||
            !ReadField(player, 0x30, state) || !state) continue;
        if (target ? owner != player : site < 0x200000 ? c.R15 != player :
            (site == 0x401a59 || site >= 0x40b710 ? c.Rdi : c.Rbx) != state) continue;

        Movement e{};
        e.site = site;
        e.ordinal = w.total;
        if (!ReadField(image, 0x46a7bd0, e.tick) || !ReadField(image, 0x45fe888, e.countdown) ||
            !ReadField(state, 0x30, e.position) || !ReadField(state, 0x50, e.motion) ||
            !ReadField(player, 0xb40, e.destination) || !ReadField(state, 0x88, e.heading) ||
            !ReadField(state, 0x90, e.speed)) return;
        const auto reg = [&](int n, auto& v) {
            std::memcpy(&v, &c.FltSave.XmmRegisters[n], sizeof(v));
        };
        // Export only identified operands, never arbitrary register lanes or pointers.
        if (site == 0x1c7d81 || site == 0x1c8020 || site == 0x1c7d86 || site == 0x1c8025) {
            reg(0, e.value);
            const auto displacement = site == 0x1c7d81 || site == 0x1c8020 ? 0x70 : 0x130;
            if (!ReadField(c.Rbp - displacement, 0, e.operand)) return;
        } else if (site == 0x1c89e5) {
            reg(5, e.value);
            reg(1, e.operand);
        } else if (site == 0x1c8b23) {
            reg(1, e.value);
            if (!ReadField(c.Rbp - 0x130, 0, e.operand)) return;
        } else if (site == 0x1c8b40) {
            reg(1, e.value);
            reg(0, e.operand);
        } else if (site == 0x1c8b67 || site == 0x4f925e) {
            reg(1, e.value[0]);
            reg(site == 0x1c8b67 ? 2 : 0, e.operand[0]);
        } else if (site == 0x4f9285) {
            reg(0, e.value);
        } else if (site == 0x401a59 || site == 0x1ca31c) {
            if (!ReadField(site == 0x401a59 ? c.Rsi : c.Rbp - 0x60, 0, e.value)) return;
        } else if (site == 0x401bd6 || site == 0x401bee || site >= 0x40b710 ||
                   site == 0x219dc5 || site == 0x21a36c) {
            reg(0, e.value[0]);
        } else if (site >= 0x1ca000 && site < 0x200000) {
            reg(1, e.value);
            if (site == 0x1ca13d) reg(2, e.operand);
        } else {
            reg(site == 0x401b6e ? 7 : site == 0x1c8972 ? 5 :
                site == 0x1c68c8 || site == 0x1c68de ? 4 : 0, e.value);
        }
        auto& next = w.count[side];
        w.moves[side][next++ % w.moves[side].size()] = e;
        return;
    }
}

static void CaptureGoalSources(DropWindow& window, const DropCall& call) {
    const auto image = base.load();
    if (call.ticks < 35910 || call.ticks > 36000) return;
    // Increase sampling before the first clock change. Movement starts at 20:00.
    const u32 stride = window.captured ? 16 : (call.ticks == 36000 ? 4 : 1);
    if ((window.total - 1) % stride != 0) {
        return;
    }
    GoalEvent e{};
    e.ordinal = window.total;
    e.site = call.site;
    e.previous = window.last_sample;
    e.previous_site = window.last_site;
    e.ticks = call.ticks;
    std::array<u64, 2> teams{};
    std::array<u64, 40> entities{};
    u64 clock{}, timer{};
    if (!ReadField(image, 0x4642740, teams) || !ReadField(image, 0x4642750, entities) ||
        !ReadField(image, 0x4642558, clock) || !ReadField(clock, 0x378, timer) ||
        !ReadField(timer, 0x10, e.counter) || !ReadField(image, 0x45fe888, e.countdown)) {
        ++window.skipped;
        return;
    }
    for (size_t side = 0; side < teams.size(); ++side) {
        u64 player{}, state{};
        if (!ReadField(teams[side], 0x288, player) || !player) {
            ++window.skipped;
            return;
        }
        const auto it = std::find(entities.begin(), entities.end(), player);
        auto& source = e.sources[side];
        if (it == entities.end() || !ReadField(player, 0x30, state) ||
            !ReadField(state, 0x30, source.position) || !ReadField(state, 0x50, source.motion)) {
            ++window.skipped;
            return;
        }
        source.index = static_cast<u32>(it - entities.begin()) + 1;
        std::array<u32, 3> angles{};
        u32 speed{};
        if (ReadField(state, 0x80, angles) && ReadField(state, 0x90, speed) &&
            (speed & 0x7fffffffu) <= 0x42000000u &&
            std::all_of(angles.begin(), angles.end(),
                        [](u32 v) { return (v & 0x7fffffffu) <= 0x41800000u; })) {
            source.direction = {angles[0], angles[1], angles[2], speed};
            source.has_direction = true;
        }
        for (size_t i = 0; i < 3; ++i) {
            if ((source.position[i] & 0x7fffffffu) > 0x42000000u ||
                (source.motion[i] & 0x7fffffffu) > 0x42000000u) {
                ++window.skipped;
                return;
            }
        }
    }
    window.last_sample = e.ordinal;
    window.last_site = e.site;
    if (window.change_count) {
        const auto& last = window.changes[(window.change_count - 1) % window.changes.size()];
        if (last.sources == e.sources && last.ticks == e.ticks && last.counter == e.counter &&
            last.countdown == e.countdown) {
            return;
        }
    }
    window.changes[window.change_count++ % window.changes.size()] = e;
}

// The seven-slot distance loop advances R14 by 16, R11 holds the slot.
static void CaptureProjection(DropWindow& window, const CONTEXT& c, u32 site) {
    // The two direct distance tests subtract [rdi] and [rsi] without projection.
    // They have no slot, velocity or multiplier. Their site identifies this case.
    if (site != 0x566d98) {
        if (window.captured == window.projections.size()) return;
        auto& p = window.projections[window.captured];
        const bool reversed = site == 0x5bec0e;
        if (ReadField(reversed ? c.Rsi : c.Rdi, 0, p.target) &&
            ReadField(reversed ? c.Rdi : c.Rsi, 0, p.origin)) {
            p.slot = 7;
            p.ordinal = window.total;
            ++window.captured;
        }
        return;
    }
    if (window.captured == window.projections.size() || c.R11 >= 7) return;
    auto& p = window.projections[window.captured];
    if (!ReadField(c.R9, 0x34, p.multiplier) || !ReadField(c.Rbx, 0, p.target) ||
        !ReadField(c.R14, 0, p.origin) || !ReadField(c.R14, 0x70, p.motion)) {
        return;
    }
    p.slot = static_cast<u32>(c.R11);
    p.ordinal = window.total;
    ++window.captured;
}
#endif

void RecordDrop(const void* context, u32 site, bool root, u32 control, const u32* in,
                const u32* out) {
    if (!recording.load(std::memory_order_relaxed) || site >= 0x80000000u) {
        return;
    }
    std::lock_guard lock{drop_mutex};
    if (!recording.load() || frozen >= drops.size()) {
        return;
    }
    auto& window = drops[frozen];
    auto& call = window.calls[window.total++ % DropCapacity];
    call.site = site | (root ? 0x80000000u : 0);
    call.control = control;
    const auto* layout = capture_layout.load();
    if (!layout || !ReadGuest(base.load() + layout->ticks, &call.ticks, sizeof(call.ticks)) ||
        call.ticks > 216000) {
        call.ticks = UINT32_MAX;
    }
#if defined(_WIN32)
    CaptureGoalSources(window, call);
    if (root && (site == 0x566d98 || site == 0x5a544b || site == 0x5bec0e) &&
        (call.ticks == 35940 || call.ticks == 35910)) {
        CaptureProjection(window, *static_cast<const CONTEXT*>(context), site);
    }
#endif
    std::memcpy(call.in, in, sizeof(call.in));
    std::memcpy(call.out, out, sizeof(call.out));
}

static void UpdateDrops(u32 match, u32 frame, const Sample& sample) {
    static u32 attempt{};
    static bool moving{};
    if (frozen < drops.size()) {
        if (match == 1 && sample.period == 0 && sample.ticks == 36000 && !recording.load()) {
            std::lock_guard lock{drop_mutex};
            attempt = frozen + 1;
            auto& current = drops[frozen];
            current.total = current.captured = current.change_count = current.skipped = 0;
            current.last_sample = current.last_site = 0;
            moving = false;
            recording.store(true);
#if defined(_WIN32)
            SetHeadingWindow(attempt);
#endif
        }
        moving |= sample.ticks < 36000;
        if (recording.load() && (sample.ticks <= 35910 || (moving && sample.ticks == 36000) ||
                                 match != 1 || frame == 7200)) {
            std::lock_guard lock{drop_mutex};
            recording.store(false);
#if defined(_WIN32)
            SetHeadingWindow(0);
#endif
            auto& window = drops[frozen++];
            window.match = 1;
            window.attempt = attempt;
            window.frame = frame;
        }
    }
    for (u32 n = 0; n < frozen; ++n) {
        auto& window = drops[n];
        if (!window.writes_logged) {
            window.writes_logged = true;
            for (u32 side = 0; side < 2; ++side) {
                const auto& moves = window.moves[side];
                const auto end = window.count[side];
                for (u32 i = end > moves.size() ? end - moves.size() : 0; i < end; ++i) {
                    const auto& e = moves[i % moves.size()];
                    std::string hex;
                    for (const auto& v : {e.position, e.motion, e.destination, e.value, e.operand}) {
                        for (auto f : v) fmt::format_to(std::back_inserter(hex), "{:08x}", f);
                    }
                    fmt::format_to(std::back_inserter(hex), "{:08x}{:08x}", e.heading, e.speed);
                    const bool target = IsDestination(e.site);
                    LOG_WARNING(Core, "{} {} {} {} {} {} {} {} {:x} {}", target ? "CCD8 T" : "CCD7 H",
                                window.attempt, side, end, i, e.ordinal, e.tick, e.countdown, e.site, hex);
                }
            }
        }
        const u32 retained = std::min(window.change_count, static_cast<u32>(window.changes.size()));
        for (int batch = 0; batch < 16 && window.changes_written < retained; ++batch) {
            const auto idx = window.change_count - retained + window.changes_written++;
            const auto& e = window.changes[idx % window.changes.size()];
            std::string hex;
            auto it = std::back_inserter(hex);
            for (const auto& source : e.sources) {
                fmt::format_to(it, "{:08x}", source.index);
                for (u32 v : source.position) fmt::format_to(it, "{:08x}", v);
                for (u32 v : source.motion) fmt::format_to(it, "{:08x}", v);
            }
            if (e.sources[0].has_direction && e.sources[1].has_direction) {
                for (const auto& source : e.sources) {
                    for (u32 v : source.direction) fmt::format_to(it, "{:08x}", v);
                }
            }
            LOG_WARNING(Core, "CCD6 G {} {} {} {} {} {:08x} {} {:08x} {} {} {} {}",
                        window.attempt, window.change_count, idx, window.skipped, e.ordinal,
                        e.site, e.previous, e.previous_site, e.ticks, e.counter, e.countdown, hex);
        }
        for (int batch = 0; batch < 12 && window.written < window.captured; ++batch) {
            std::string hex;
            hex.reserve(960);
            for (int i = 0; i < 10 && window.written < window.captured; ++i) {
                const auto& p = window.projections[window.written++];
                auto it = std::back_inserter(hex);
                fmt::format_to(it, "{:08x}{:08x}{:08x}", p.ordinal, p.slot,
                               static_cast<u32>(p.multiplier));
                for (u32 v : p.target) fmt::format_to(it, "{:08x}", v);
                for (u32 v : p.origin) fmt::format_to(it, "{:08x}", v);
                for (u32 v : p.motion) fmt::format_to(it, "{:08x}", v);
            }
            LOG_WARNING(Core, "CCD5 P {} {} {}", window.attempt, window.captured, hex);
        }
        const u32 size = std::min(window.total, DropCapacity);
        for (int batch = 0; batch < 32 && window.emitted < size; ++batch) {
            const u32 start = window.emitted;
            std::string hex;
            hex.reserve(1056);
            while (window.emitted < size && window.emitted - start < 12) {
                const auto& c = window.calls[(window.total - size + window.emitted++) % DropCapacity];
                auto it = std::back_inserter(hex);
                fmt::format_to(it, "{:08x}{:08x}{:08x}", c.site, c.control, c.ticks);
                for (u32 v : c.in) fmt::format_to(it, "{:08x}", v);
                for (u32 v : c.out) fmt::format_to(it, "{:08x}", v);
            }
            LOG_WARNING(Core, "CCD4 D {} {} {} {} {} {}", window.match, window.attempt,
                        window.frame, window.total, start, hex);
        }
    }
}

void Frame() {
    const auto* l = capture_layout.load();
    const u32 match = g_match.load();
    if (!l || !match || frame_number.load() >= 7201) {
        recording.store(false, std::memory_order_relaxed);
#if defined(_WIN32)
        SetHeadingWindow(0);
#endif
        return;
    }
    const auto frame = ++frame_number;
    if (frame > 7200) {
        return;
    }
    const auto us = Micros();
    const auto origin = base.load();
    Sample sample;
    if (!ReadSample(origin, *l, &sample)) {
        return;
    }
    UpdateDrops(match, frame, sample);
    // Preserve float bits for exact comparisons and slot order even for absent players.
    std::array<u32, 45> values{};
    u32 mask = 0;
    const auto position = [&](int slot, u64 offset) {
        float pos[3]{};
        if (ReadGuest(origin + offset, pos, sizeof(pos)) && Plausible(pos[0], pos[2]) &&
            std::isfinite(pos[1]) && std::fabs(pos[1]) < 32.0f) {
            mask |= 1u << slot;
            for (int i = 0; i < 3; ++i) {
                values[slot * 3 + i] = std::bit_cast<u32>(pos[i]);
            }
        }
    };
    position(0, l->puck);
    for (int i = 0; i < SLOT_COUNT; ++i) {
        const auto at = l->slots + i * SLOT_SIZE;
        s32 head[2]{};
        if (ReadGuest(origin + at - SLOT_ACTIVE, head, sizeof(head)) && head[0] == 1 &&
            (head[1] == 0 || head[1] == 1)) {
            position(1 + i, at);
        }
    }
    s32 end_ticks;
    if (!(mask & 1) || !ReadGuest(origin + l->ticks, &end_ticks, 4) ||
        end_ticks != sample.ticks || match != g_match.load()) {
        return;
    }
    std::string hex;
    hex.reserve(360);
    for (const auto value : values) {
        fmt::format_to(std::back_inserter(hex), "{:08x}", value);
    }
    LOG_WARNING(Core, "CCD2 F {} {} {} {} {} {} {} {} {:016x} {}", us, frame, match,
                sample.period, sample.ticks, random_calls.load(), last_math.load(), mask,
                XXH3_64bits(values.data(), sizeof(values)), hex);
}
} // namespace CrossCrease::Desync
