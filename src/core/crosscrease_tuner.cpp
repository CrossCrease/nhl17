// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/crosscrease_tuner.h"

#include <array>
#include <atomic>
#include <cstring>
#include <mutex>
#include <span>
#include <nlohmann/json.hpp>

#include "common/logging/log.h"
#include "core/crosscrease_live.h"

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

namespace CrossCreaseTuner {
namespace {

using Json = nlohmann::json;

struct Slider {
    const char* key;
    u64 registration;
    u64 competitive;
    int stock;
};

// CUSA04326 01.08 gTweakByGameStyle integer arrays, Competitive (index 2).
constexpr Slider Update[] = {
    {"_PLAYER_SPEED_HUMAN", 0x4936948, 0x40406a8, 50},
    {"_PLAYER_SPEED_CPU", 0x49368f0, 0x4040698, 50},
    {"AccelerationLevel", 0x49351e8, 0x40402e8, 65},
    {"AccelerationLevelCPU", 0x4935240, 0x40402f8, 65},
    {"_PLAYER_AGILITY_HUMAN", 0x49369f8, 0x40406c8, 50},
    {"_PLAYER_AGILITY_CPU", 0x49369a0, 0x40406b8, 50},
    {"FatigueLevel", 0x4934f28, 0x4040268, 50},
    {"FatigueEffectLevelCPU", 0x4935138, 0x40402c8, 50},
    {"FatigueRecoveryLevel", 0x49350e0, 0x40402b8, 50},
    {"FatigueRecoveryLevelCPU", 0x4935190, 0x40402d8, 50},
    {"_SKATING_PENALTY_HUMAN", 0x4937290, 0x4040858, 0},
    {"_SKATING_PENALTY_CPU", 0x4937238, 0x4040848, 0},
    {"_BACK_SKATING_PENALTY", 0x4937ff8, 0x4040ac8, 50},
    {"_HUSTLE_EFFECT", 0x4936a50, 0x40406d8, 0},
    {"WristShotAccuracyLevel", 0x4935558, 0x4040388, 55},
    {"WristShotAccuracyLevelCPU", 0x49355b0, 0x4040398, 55},
    {"WristShotPowerLevel", 0x4935608, 0x40403a8, 50},
    {"WristShotPowerLevelCPU", 0x4935660, 0x40403b8, 50},
    {"SlapShotAccuracyLevel", 0x49356b8, 0x40403c8, 50},
    {"SlapShotAccuracyLevelCPU", 0x4935710, 0x40403d8, 50},
    {"SlapShotPowerLevel", 0x4935768, 0x40403e8, 50},
    {"SlapShotPowerLevelCPU", 0x49357c0, 0x40403f8, 50},
    {"OneTimerAccuracyLevel", 0x4936268, 0x4040598, 50},
    {"OneTimerAccuracyLevelCPU", 0x49362c0, 0x40405a8, 50},
    {"PassAssistLevel", 0x4935818, 0x4040408, 33},
    {"_PASS_SPEED_MIN", 0x4938208, 0x4040b28, 35},
    {"PassSpeedLevel", 0x4935870, 0x4040418, 65},
    {"SaucerPassSpeedLevel", 0x4935978, 0x4040448, 50},
    {"PassAccuracyLevel", 0x49358c8, 0x4040428, 50},
    {"PassAccuracyLevelCPU", 0x4935920, 0x4040438, 50},
    {"PassInterceptionLevel", 0x49359d0, 0x4040458, 80},
    {"PassInterceptionLevelCPU", 0x4935a28, 0x4040468, 80},
    {"PassReceptionLevel", 0x4935a80, 0x4040478, 33},
    {"PassReceptionLevelCPU", 0x4935ad8, 0x4040488, 33},
    {"_PASS_RECEPTION_REACTION_HUMAN", 0x4937340, 0x4040878, 20},
    {"_PASS_RECEPTION_REACTION_CPU", 0x49372e8, 0x4040868, 20},
    {"_PASS_RECEPTION_PUCK_CONTROL_EFFECT_HUMAN", 0x49373f0, 0x4040898, 50},
    {"_PASS_RECEPTION_PUCK_CONTROL_EFFECT_CPU", 0x4937398, 0x4040888, 50},
    {"_PASS_RECEPTION_PUCK_SPEED_EFFECT_HUMAN", 0x49374a0, 0x40408b8, 50},
    {"_PASS_RECEPTION_PUCK_SPEED_EFFECT_CPU", 0x4937448, 0x40408a8, 50},
    {"_PASS_RECEPTION_PICKUP_TYPE_EFFECT_HUMAN", 0x4937550, 0x40408d8, 50},
    {"_PASS_RECEPTION_PICKUP_TYPE_EFFECT_CPU", 0x49374f8, 0x40408c8, 50},
    {"_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_HUMAN", 0x4937600, 0x40408f8, 70},
    {"_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_CPU", 0x49375a8, 0x40408e8, 70},
    {"GoalieReactionLevel", 0x4936528, 0x4040618, 50},
    {"GoalieReactionLevelCPU", 0x4936580, 0x4040628, 50},
    {"_GOALIE_CROSS_CREASE_REACTION_HUMAN", 0x4937b80, 0x40409f8, 50},
    {"_GOALIE_CROSS_CREASE_REACTION_CPU", 0x4937b28, 0x40409e8, 50},
    {"_GOALIE_DEFLECTION_REACTION_HUMAN", 0x4937c30, 0x4040a18, 50},
    {"_GOALIE_DEFLECTION_REACTION_CPU", 0x4937bd8, 0x4040a08, 50},
    {"GoalieScreenEffectLevel", 0x4936108, 0x4040558, 60},
    {"GoalieScreenEffectLevelCPU", 0x4936160, 0x4040568, 60},
    {"_GOALIE_SCREEN_PERSISTENCE_HUMAN", 0x4937ce0, 0x4040a38, 60},
    {"_GOALIE_SCREEN_PERSISTENCE_CPU", 0x4937c88, 0x4040a28, 60},
    {"GoaliePassFrequencyLevel", 0x4935fa8, 0x4040518, 83},
    {"GoalieCoverPuckFrequencyLevel", 0x4936000, 0x4040528, 33},
};

// CUSA04326 01.00 has a single pass speed and no minimum speed row.
constexpr Slider Original[] = {
    {"_PLAYER_SPEED_HUMAN", 0x4881d98, 0x3f96768, 50},
    {"_PLAYER_SPEED_CPU", 0x4881d40, 0x3f96758, 50},
    {"AccelerationLevel", 0x4880638, 0x3f963a8, 65},
    {"AccelerationLevelCPU", 0x4880690, 0x3f963b8, 65},
    {"_PLAYER_AGILITY_HUMAN", 0x4881e48, 0x3f96788, 50},
    {"_PLAYER_AGILITY_CPU", 0x4881df0, 0x3f96778, 50},
    {"FatigueLevel", 0x4880378, 0x3f96328, 50},
    {"FatigueEffectLevelCPU", 0x4880588, 0x3f96388, 50},
    {"FatigueRecoveryLevel", 0x4880530, 0x3f96378, 50},
    {"FatigueRecoveryLevelCPU", 0x48805e0, 0x3f96398, 50},
    {"_SKATING_PENALTY_HUMAN", 0x48826e0, 0x3f96918, 0},
    {"_SKATING_PENALTY_CPU", 0x4882688, 0x3f96908, 0},
    {"_BACK_SKATING_PENALTY", 0x4883448, 0x3f96b88, 50},
    {"_HUSTLE_EFFECT", 0x4881ea0, 0x3f96798, 0},
    {"WristShotAccuracyLevel", 0x48809a8, 0x3f96448, 55},
    {"WristShotAccuracyLevelCPU", 0x4880a00, 0x3f96458, 55},
    {"WristShotPowerLevel", 0x4880a58, 0x3f96468, 50},
    {"WristShotPowerLevelCPU", 0x4880ab0, 0x3f96478, 50},
    {"SlapShotAccuracyLevel", 0x4880b08, 0x3f96488, 50},
    {"SlapShotAccuracyLevelCPU", 0x4880b60, 0x3f96498, 50},
    {"SlapShotPowerLevel", 0x4880bb8, 0x3f964a8, 50},
    {"SlapShotPowerLevelCPU", 0x4880c10, 0x3f964b8, 50},
    {"OneTimerAccuracyLevel", 0x48816b8, 0x3f96658, 50},
    {"OneTimerAccuracyLevelCPU", 0x4881710, 0x3f96668, 50},
    {"PassAssistLevel", 0x4880c68, 0x3f964c8, 33},
    {"PassSpeedLevel", 0x4880cc0, 0x3f964d8, 50},
    {"SaucerPassSpeedLevel", 0x4880dc8, 0x3f96508, 50},
    {"PassAccuracyLevel", 0x4880d18, 0x3f964e8, 50},
    {"PassAccuracyLevelCPU", 0x4880d70, 0x3f964f8, 50},
    {"PassInterceptionLevel", 0x4880e20, 0x3f96518, 80},
    {"PassInterceptionLevelCPU", 0x4880e78, 0x3f96528, 80},
    {"PassReceptionLevel", 0x4880ed0, 0x3f96538, 33},
    {"PassReceptionLevelCPU", 0x4880f28, 0x3f96548, 33},
    {"_PASS_RECEPTION_REACTION_HUMAN", 0x4882790, 0x3f96938, 20},
    {"_PASS_RECEPTION_REACTION_CPU", 0x4882738, 0x3f96928, 20},
    {"_PASS_RECEPTION_PUCK_CONTROL_EFFECT_HUMAN", 0x4882840, 0x3f96958, 50},
    {"_PASS_RECEPTION_PUCK_CONTROL_EFFECT_CPU", 0x48827e8, 0x3f96948, 50},
    {"_PASS_RECEPTION_PUCK_SPEED_EFFECT_HUMAN", 0x48828f0, 0x3f96978, 50},
    {"_PASS_RECEPTION_PUCK_SPEED_EFFECT_CPU", 0x4882898, 0x3f96968, 50},
    {"_PASS_RECEPTION_PICKUP_TYPE_EFFECT_HUMAN", 0x48829a0, 0x3f96998, 50},
    {"_PASS_RECEPTION_PICKUP_TYPE_EFFECT_CPU", 0x4882948, 0x3f96988, 50},
    {"_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_HUMAN", 0x4882a50, 0x3f969b8, 70},
    {"_PASS_RECEPTION_BOUNCE_SPIN_EFFECT_CPU", 0x48829f8, 0x3f969a8, 70},
    {"GoalieReactionLevel", 0x4881978, 0x3f966d8, 50},
    {"GoalieReactionLevelCPU", 0x48819d0, 0x3f966e8, 50},
    {"_GOALIE_CROSS_CREASE_REACTION_HUMAN", 0x4882fd0, 0x3f96ab8, 50},
    {"_GOALIE_CROSS_CREASE_REACTION_CPU", 0x4882f78, 0x3f96aa8, 50},
    {"_GOALIE_DEFLECTION_REACTION_HUMAN", 0x4883080, 0x3f96ad8, 50},
    {"_GOALIE_DEFLECTION_REACTION_CPU", 0x4883028, 0x3f96ac8, 50},
    {"GoalieScreenEffectLevel", 0x4881558, 0x3f96618, 60},
    {"GoalieScreenEffectLevelCPU", 0x48815b0, 0x3f96628, 60},
    {"_GOALIE_SCREEN_PERSISTENCE_HUMAN", 0x4883130, 0x3f96af8, 60},
    {"_GOALIE_SCREEN_PERSISTENCE_CPU", 0x48830d8, 0x3f96ae8, 60},
    {"GoaliePassFrequencyLevel", 0x48813f8, 0x3f965d8, 83},
    {"GoalieCoverPuckFrequencyLevel", 0x4881450, 0x3f965e8, 33},
};
std::span<const Slider> sliders;
std::string_view build;
static_assert(std::size(Original) <= std::size(Update));

using Values = std::array<int, std::size(Update)>;
// Arena loading repopulates the working column from the preset. Keep both
// in sync from setup through teardown, even if the working storage moves.
struct Target {
    int* preset;
    int* current;
};
using Targets = std::array<Target, std::size(Update)>;

std::atomic<u64> base{};
std::mutex mutex;
const void* owner{};
std::string match;
std::string applied_revision;
Values originals{};
Values selected{};
const void* staged_owner{};
std::string revision;
Json staged;

template <typename T>
bool Read(u64 address, T& value) {
    return CrossCreaseLive::CopyGuestData(reinterpret_cast<const void*>(address),
                                         reinterpret_cast<char*>(&value), sizeof(T));
}

bool Resolve(Targets& targets) {
    for (size_t i = 0; i < sliders.size(); ++i) {
        const auto& slider = sliders[i];
        u64 object{}, name{}, preset{}, data{};
        int type{};
        const std::string expected = std::string("gTweakByGameStyle") + slider.key;
        std::string found(expected.size() + 1, '\0');
        if (!Read(base.load() + slider.registration + 0x50, object) || !object ||
            !Read(object, type) || type != 13 || !Read(object + 8, name) ||
            !CrossCreaseLive::CopyGuestData(reinterpret_cast<const void*>(name), found.data(),
                                           found.size()) ||
            std::memcmp(found.data(), expected.c_str(), found.size()) != 0 ||
            !Read(object + 0x30, preset) || preset + 8 != base.load() + slider.competitive ||
            !Read(object + 0x38, data) || !data || data % alignof(int) != 0) {
            return false;
        }
        auto& target = targets[i];
        target = {reinterpret_cast<int*>(preset + 8), reinterpret_cast<int*>(data + 8)};
#ifdef _WIN32
        for (auto* slot : {target.preset, target.current}) {
            MEMORY_BASIC_INFORMATION info{};
            if (!VirtualQuery(slot, &info, sizeof(info)) || info.State != MEM_COMMIT ||
                info.Protect != PAGE_READWRITE) {
                return false;
            }
        }
#endif
    }
    return true;
}

void Restore() {
    if (!owner) {
        return;
    }
    Targets targets{};
    if (Resolve(targets)) {
        for (size_t i = 0; i < sliders.size(); ++i) {
            std::atomic_ref(*targets[i].preset).store(originals[i]);
            std::atomic_ref(*targets[i].current).store(originals[i]);
        }
        LOG_WARNING(NpHandler, "Online sliders restored after match");
    } else {
        LOG_ERROR(NpHandler, "Online settings registration changed during match");
    }
    owner = nullptr;
    match.clear();
    applied_revision.clear();
}

bool Decode(const Json& settings, Values& values) {
    if (!settings.is_object() || settings.at("schema") != 1 || settings.at("game") != "nhl17" ||
        settings.at("title") != "CUSA04326" || settings.at("version") != std::string(build) ||
        !settings.at("generation").is_number_unsigned() || settings.at("generation") == 0) {
        return false;
    }
    const auto& fields = settings.at("values");
    if (!fields.is_object() || fields.size() != sliders.size()) {
        return false;
    }
    for (size_t i = 0; i < sliders.size(); ++i) {
        const auto& n = fields.at(sliders[i].key);
        const int max = std::string_view(sliders[i].key) == "_HUSTLE_EFFECT" ? 1 : 100;
        if (!n.is_number_unsigned() || n > max) {
            return false;
        }
        values[i] = n.get<int>();
    }
    return build == "1.00" || fields.at("_PASS_SPEED_MIN") <= fields.at("PassSpeedLevel");
}

} // namespace

void Start(u64 address, std::string_view title, std::string_view version) {
#ifdef _WIN32
    if (title == "CUSA04326" && (version == "01.08" || version == "01.00")) {
        const bool update = version == "01.08";
        sliders = update ? std::span<const Slider>(Update) : std::span<const Slider>(Original);
        build = update ? "1.08" : "1.00";
        base.store(address);
    }
#endif
}

void Disconnect(const void* connection) {
    std::lock_guard lock(mutex);
    if (connection == staged_owner) {
        staged_owner = nullptr;
        staged.clear();
        revision.clear();
    }
    if (connection == owner) {
        Restore();
    }
}

std::string Receive(const void* connection, std::string_view message) {
    if (!base.load() || message.size() > 8192) {
        return {};
    }
    std::lock_guard lock(mutex);
    try {
        const Json request = Json::parse(message);
        const auto action = request.at("action").get<std::string>();
        if (action == "release") {
            if (owner == connection && request.at("match") == match) {
                Restore();
            }
            return {};
        }
        const auto key = request.at("revision").get<std::string>();
        if (key.empty() || (action != "apply" && action != "stage") ||
            (owner && (owner != connection || action == "stage" || key != applied_revision))) {
            return {};
        }
        const bool cached = action == "apply" && !request.contains("settings");
        if (cached && (connection != staged_owner || key != revision)) {
            if (build == "1.08" && !owner) {
                return Json{{"action", "fetch"}, {"nonce", request.at("nonce")},
                            {"match", request.at("match")}, {"revision", key}}.dump();
            }
            return {};
        }
        const auto& settings = cached ? staged : request.at("settings");
        Values values{};
        if (!Decode(settings, values)) {
            return {};
        }
        if (action == "stage") {
            staged = settings;
            staged_owner = connection;
            revision = key;
            LOG_WARNING(NpHandler, "Online sliders available: generation {}",
                        settings.at("generation").get<u64>());
            return {};
        }
        const auto id = request.at("match").get<std::string>();
        const auto nonce = request.at("nonce").get<std::string>();
        if (id.empty() || nonce.empty() ||
            (owner && (owner != connection || match != id || values != selected))) {
            return {};
        }
        Targets targets{};
        if (!Resolve(targets)) {
            LOG_ERROR(NpHandler, "Online slider registration check failed");
            return {};
        }
        if (!owner) {
            for (size_t i = 0; i < sliders.size(); ++i) {
                originals[i] = std::atomic_ref(*targets[i].preset).load();
                if (originals[i] != sliders[i].stock ||
                    std::atomic_ref(*targets[i].current).load() != originals[i]) {
                    LOG_ERROR(NpHandler, "Unexpected initial Competitive preset for {}", sliders[i].key);
                    return {};
                }
            }
            owner = connection;
            match = id;
            applied_revision = key;
            selected = values;
            for (size_t i = 0; i < sliders.size(); ++i) {
                std::atomic_ref(*targets[i].preset).store(values[i]);
                std::atomic_ref(*targets[i].current).store(values[i]);
            }
        }
        Json result = {{"nonce", nonce}, {"match", id}, {"generation", settings.at("generation")}};
        auto& actual = result["values"];
        for (size_t i = 0; i < sliders.size(); ++i) {
            const int v = std::atomic_ref(*targets[i].current).load();
            if (v != values[i] || std::atomic_ref(*targets[i].preset).load() != v) {
                Restore();
                return {};
            }
            actual[sliders[i].key] = v;
        }
        if (!cached) {
            staged = settings;
            staged_owner = connection;
            revision = key;
        }
        LOG_WARNING(NpHandler, "Online sliders applied: generation {}, {} fields, cached {}",
                    settings.at("generation").get<u64>(), sliders.size(), cached);
        return result.dump();
    } catch (const Json::exception&) {
        return {};
    }
}

} // namespace CrossCreaseTuner
