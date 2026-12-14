// SPDX-FileCopyrightText: Copyright 2026 CrossCrease
// SPDX-License-Identifier: GPL-2.0-or-later

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <vector>

#include <fmt/format.h>

#include "common/input_latency.h"
#include "common/logging/log.h"

namespace Common::InputLatency {

namespace {

using Clock = std::chrono::steady_clock;

u64 NowNs() {
    return static_cast<u64>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(Clock::now().time_since_epoch())
            .count());
}

struct Probe {
    u32 seq = 0;
    const char* what = "";
    u64 event_delay = 0;
    u64 t_input = 0;
    u64 t_read = 0;
    u64 t_frame = 0;
    u64 t_ready = 0;
    u64 t_shown = 0;
    u64 t_screen = 0;
    u64 serial = 0;     // guest flip serial of the first frame submitted after the read
    u64 present_id = 0; // swapchain present id of that frame
    u64 frames_ahead = 0;
    size_t queue_depth = 0;
    bool active = false;
};

// Stage indices for the running summary.
enum Stage : int { PadToRead, ReadToFrame, FrameToReady, ReadyToShown, ShownToScreen, Ours, Total,
                   StageCount };
constexpr std::array<const char*, StageCount> stage_names{
    "pad->read", "read->frame(game)", "frame->ready", "ready->shown", "shown->screen",
    "runtime total", "pad->screen"};

struct PadReadStats {
    u64 single_reads = 0;
    u64 multi_reads = 0;
    u64 requested = 0;
    u64 returned = 0;
    int max_left = 0;
    u64 window_start = 0;
    u64 age_sum_us = 0; // age of the newest state each read returned
    u64 age_max_us = 0;
    u64 queued = 0;   // states added to a pad queue
    u64 replaced = 0; // changes that replaced the newest queued state
};

// Spacing of game frames as they were presented and as they reached the screen.
struct Pacing {
    u64 last = 0;
    u64 window_start = 0;
    std::vector<double> intervals;

    void Add(const char* what, u64 now) {
        if (last != 0) {
            intervals.push_back(static_cast<double>(now - last) / 1'000'000.0);
        }
        last = now;
        if (window_start == 0) {
            window_start = now;
        }
        if (now - window_start < 5'000'000'000ULL || intervals.size() < 2) {
            return;
        }
        double mean = 0.0;
        for (const double v : intervals) {
            mean += v;
        }
        mean /= intervals.size();
        double variance = 0.0;
        for (const double v : intervals) {
            variance += (v - mean) * (v - mean);
        }
        std::ranges::sort(intervals);
        LOG_INFO(Debug,
                 "Frame pacing ({}) in 5 s: frames {} mean {:.2f} ms stddev {:.2f} min {:.2f} p99 "
                 "{:.2f} max {:.2f}",
                 what, intervals.size(), mean, std::sqrt(variance / intervals.size()),
                 intervals.front(), intervals[intervals.size() * 99 / 100], intervals.back());
        intervals.clear();
        window_start = now;
    }
};

struct State {
    std::mutex mutex;
    Pacing presented_pacing{};
    Pacing screen_pacing{};
    u64 last_screen_id = 0;
    std::array<Probe, 32> probes{};
    u32 next_seq = 0;
    u64 guest_serial = 0;  // frames submitted by the game
    u64 queued_serial = 0; // frames that reached the present queue
    bool display_stage = false;
    std::array<std::vector<double>, StageCount> samples{};
    u32 finished = 0;
    PadReadStats pad{};
};

State& GetState() {
    static State state;
    return state;
}

double Ms(u64 from, u64 to) {
    return (to > from && from != 0) ? static_cast<double>(to - from) / 1'000'000.0 : 0.0;
}

double Percentile(std::vector<double> values, double p) {
    if (values.empty()) {
        return 0.0;
    }
    std::sort(values.begin(), values.end());
    const size_t index = std::min(values.size() - 1, static_cast<size_t>(p * values.size()));
    return values[index];
}

void Finish(State& s, Probe& probe) {
    const u64 end = probe.t_screen != 0 ? probe.t_screen : probe.t_shown;
    const double stages[StageCount] = {
        Ms(probe.t_input, probe.t_read),
        Ms(probe.t_read, probe.t_frame),
        Ms(probe.t_frame, probe.t_ready),
        Ms(probe.t_ready, probe.t_shown),
        Ms(probe.t_shown, probe.t_screen),
        Ms(probe.t_input, probe.t_read) + Ms(probe.t_frame, end),
        Ms(probe.t_input, end),
    };
    LOG_INFO(Debug,
             "Input latency #{} {}: pad->read {:.1f} ms | read->frame(game) {:.1f} | frame->ready "
             "{:.1f} | ready->shown {:.1f} (queue {}, frames ahead {}) | shown->screen {} | "
             "runtime total {:.1f} | pad->screen {:.1f} | sdl queue {:.1f}",
             probe.seq, probe.what, stages[PadToRead], stages[ReadToFrame], stages[FrameToReady],
             stages[ReadyToShown], probe.queue_depth, probe.frames_ahead,
             probe.t_screen != 0 ? fmt::format("{:.1f}", stages[ShownToScreen])
                                 : std::string{"n/a"},
             stages[Ours], stages[Total], static_cast<double>(probe.event_delay) / 1'000'000.0);
    for (int i = 0; i < StageCount; ++i) {
        s.samples[i].push_back(stages[i]);
    }
    probe.active = false;
    if (++s.finished % 16 == 0) {
        std::string summary;
        for (int i = 0; i < StageCount; ++i) {
            if (i == ShownToScreen && !s.display_stage) {
                continue;
            }
            summary += fmt::format("{} {:.1f}/{:.1f}  ", stage_names[i],
                                   Percentile(s.samples[i], 0.5), Percentile(s.samples[i], 0.9));
        }
        LOG_INFO(Debug, "Input latency summary over {} presses (median/p90 ms): {}",
                 s.samples[0].size(), summary);
        if (s.samples[0].size() >= 64) {
            for (auto& v : s.samples) {
                v.clear();
            }
        }
    }
}

void ExpireOld(State& s, u64 now) {
    for (auto& probe : s.probes) {
        if (probe.active && now - probe.t_input > 3'000'000'000ULL) {
            LOG_INFO(Debug, "Input latency #{} {}: dropped, not on screen after 3 s (stage {})",
                     probe.seq, probe.what,
                     probe.t_read == 0    ? "read"
                     : probe.t_frame == 0 ? "frame"
                     : probe.t_ready == 0 ? "ready"
                     : probe.t_shown == 0 ? "shown"
                                          : "screen");
            probe.active = false;
        }
    }
}

} // namespace

bool Enabled() {
    static const bool enabled = [] {
        const char* env = std::getenv("SHADPS4_LOG_INPUT_LATENCY");
        return env != nullptr && std::string_view{env} == "1";
    }();
    return enabled;
}

u32 OnInput(const char* what, u64 event_delay_ns) {
    if (!Enabled()) {
        return 0;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    const u64 now = NowNs();
    ExpireOld(s, now);
    auto it = std::ranges::find_if(s.probes, [](const Probe& p) { return !p.active; });
    if (it == s.probes.end()) {
        return s.next_seq;
    }
    *it = Probe{.seq = ++s.next_seq,
                .what = what,
                .event_delay = event_delay_ns,
                .t_input = now,
                .active = true};
    return it->seq;
}

void OnPadRead(u32 newest_seq, int requested, int returned, int left_in_queue, u64 newest_age_us) {
    if (!Enabled()) {
        return;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    const u64 now = NowNs();
    auto& pad = s.pad;
    if (pad.window_start == 0) {
        pad.window_start = now;
    }
    (requested > 1 ? pad.multi_reads : pad.single_reads)++;
    pad.requested += requested;
    pad.returned += returned;
    pad.max_left = std::max(pad.max_left, left_in_queue);
    pad.age_sum_us += newest_age_us;
    pad.age_max_us = std::max(pad.age_max_us, newest_age_us);
    if (now - pad.window_start >= 5'000'000'000ULL) {
        const u64 reads = pad.single_reads + pad.multi_reads;
        LOG_INFO(Debug,
                 "Pad reads in 5 s: single {} multi {} avg requested {:.1f} avg returned {:.1f} "
                 "most left in queue {}; states queued {} replaced {}; newest state age avg "
                 "{:.1f} ms max {:.1f} ms",
                 pad.single_reads, pad.multi_reads,
                 reads ? static_cast<double>(pad.requested) / reads : 0.0,
                 reads ? static_cast<double>(pad.returned) / reads : 0.0, pad.max_left,
                 pad.queued, pad.replaced,
                 reads ? pad.age_sum_us / 1000.0 / reads : 0.0, pad.age_max_us / 1000.0);
        pad = PadReadStats{.window_start = now};
    }
    if (newest_seq == 0) {
        return;
    }
    for (auto& probe : s.probes) {
        if (probe.active && probe.t_read == 0 && probe.seq <= newest_seq) {
            probe.t_read = now;
        }
    }
}

void OnStateQueued(bool replaced) {
    if (!Enabled()) {
        return;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    (replaced ? s.pad.replaced : s.pad.queued)++;
}

void OnGuestFlip() {
    if (!Enabled()) {
        return;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    const u64 now = NowNs();
    const u64 serial = ++s.guest_serial;
    for (auto& probe : s.probes) {
        if (probe.active && probe.t_read != 0 && probe.t_frame == 0) {
            probe.t_frame = now;
            probe.serial = serial;
        }
    }
}

u64 OnFlipQueued(size_t queue_depth) {
    if (!Enabled()) {
        return 0;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    const u64 now = NowNs();
    const u64 serial = ++s.queued_serial;
    for (auto& probe : s.probes) {
        if (probe.active && probe.serial == serial && probe.t_ready == 0) {
            probe.t_ready = now;
            probe.queue_depth = queue_depth;
        }
    }
    return serial;
}

void OnPresented(u64 serial, u64 present_id) {
    if (!Enabled() || serial == 0) {
        return;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    const u64 now = NowNs();
    s.display_stage = present_id != 0;
    s.presented_pacing.Add("presented", now);
    for (auto& probe : s.probes) {
        if (probe.active && probe.serial == serial && probe.t_shown == 0) {
            probe.t_shown = now;
            probe.present_id = present_id;
            probe.frames_ahead = s.guest_serial - serial;
            if (present_id == 0) {
                Finish(s, probe);
            }
        }
    }
}

void OnDisplayed(u64 present_id) {
    if (!Enabled()) {
        return;
    }
    auto& s = GetState();
    std::scoped_lock lock{s.mutex};
    const u64 now = NowNs();
    if (present_id > s.last_screen_id) {
        s.last_screen_id = present_id;
        s.screen_pacing.Add("on screen", now);
    }
    for (auto& probe : s.probes) {
        if (probe.active && probe.t_shown != 0 && probe.present_id != 0 &&
            probe.present_id <= present_id) {
            probe.t_screen = now;
            Finish(s, probe);
        }
    }
}

} // namespace Common::InputLatency
