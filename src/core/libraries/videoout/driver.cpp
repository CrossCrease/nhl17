// SPDX-FileCopyrightText: Copyright 2025-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "core/desync.h"
#include <algorithm>
#include <cstdlib>
#include <limits>
#include <vector>
#include "common/assert.h"
#include "common/debug.h"
#include "common/input_latency.h"
#include "common/thread.h"
#include "core/crosscrease_live.h"
#include "core/debug_state.h"
#include "core/emulator_settings.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/videoout/driver.h"
#include "core/libraries/videoout/videoout_error.h"
#include "imgui/renderer/imgui_core.h"
#include "video_core/amdgpu/liverpool.h"
#include "video_core/renderer_vulkan/vk_presenter.h"

extern std::unique_ptr<Vulkan::Presenter> presenter;
extern std::unique_ptr<AmdGpu::Liverpool> liverpool;

namespace Libraries::VideoOut {

constexpr static bool Is32BppPixelFormat(PixelFormat format) {
    switch (format) {
    case PixelFormat::A8R8G8B8Srgb:
    case PixelFormat::A8B8G8R8Srgb:
    case PixelFormat::A2R10G10B10:
    case PixelFormat::A2R10G10B10Srgb:
    case PixelFormat::A2R10G10B10Bt2020Pq:
        return true;
    default:
        return false;
    }
}

constexpr u32 PixelFormatBpp(PixelFormat pixel_format) {
    switch (pixel_format) {
    case PixelFormat::A16R16G16B16Float:
        return 8;
    default:
        return 4;
    }
}

VideoOutDriver::VideoOutDriver(u32 width, u32 height) {
    main_port.resolution.full_width = width;
    main_port.resolution.full_height = height;
    main_port.resolution.pane_width = width;
    main_port.resolution.pane_height = height;
    present_thread = std::jthread([&](std::stop_token token) { PresentThread(token); });
}

VideoOutDriver::~VideoOutDriver() = default;

int VideoOutDriver::Open(const ServiceThreadParams* params) {
    if (main_port.is_open) {
        return ORBIS_VIDEO_OUT_ERROR_RESOURCE_BUSY;
    }
    main_port.is_open = true;
    liverpool->SetVoPort(&main_port);
    return 1;
}

void VideoOutDriver::Close(s32 handle) {
    std::scoped_lock lock{mutex};

    // Mark as closed
    main_port.is_open = false;
    main_port.flip_rate = 0;
    main_port.prev_index = -1;
    main_port.pending_flips.fill(0);

    // Clear port information
    std::memset(main_port.buffer_labels.data(), 0, sizeof(main_port.buffer_labels));
    std::memset(main_port.groups.data(), 0, sizeof(main_port.groups));
    std::memset(&main_port.vblank_status, 0, sizeof(main_port.vblank_status));
    main_port.flip_status = FlipStatus{};

    // Re-initialize buffers
    std::memset(main_port.buffer_slots.data(), 0, sizeof(main_port.buffer_slots));
    for (auto& buffer : main_port.buffer_slots) {
        buffer.group_index = -1;
    }

    // Clear events
    for (auto event : main_port.flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.flip_events.clear();
    for (auto event : main_port.vblank_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->RemoveEvent(static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                                Kernel::OrbisKernelEvent::Filter::VideoOut);
        }
    }
    main_port.vblank_events.clear();
}

VideoOutPort* VideoOutDriver::GetPort(int handle) {
    if (handle != 1) [[unlikely]] {
        return nullptr;
    }
    return &main_port;
}

int VideoOutDriver::RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses,
                                    s32 bufferNum, const BufferAttribute* attribute) {
    const s32 group_index = port->FindFreeGroup();
    if (group_index >= MaxDisplayBufferGroups) {
        return ORBIS_VIDEO_OUT_ERROR_NO_EMPTY_SLOT;
    }

    if (startIndex + bufferNum > MaxDisplayBuffers || startIndex > MaxDisplayBuffers ||
        bufferNum > MaxDisplayBuffers) {
        LOG_ERROR(Lib_VideoOut,
                  "Attempted to register too many buffers startIndex = {}, bufferNum = {}",
                  startIndex, bufferNum);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    const s32 end_index = startIndex + bufferNum;
    if (bufferNum > 0 &&
        std::any_of(port->buffer_slots.begin() + startIndex, port->buffer_slots.begin() + end_index,
                    [](auto& buffer) { return buffer.group_index != -1; })) {
        return ORBIS_VIDEO_OUT_ERROR_SLOT_OCCUPIED;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "startIndex = {}, bufferNum = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             startIndex, bufferNum, GetPixelFormatString(attribute->pixel_format),
             attribute->aspect_ratio, static_cast<u32>(attribute->tiling_mode), attribute->width,
             attribute->height, attribute->pitch_in_pixel, attribute->option);

    auto& group = port->groups[group_index];
    std::memcpy(&group.attrib, attribute, sizeof(BufferAttribute));
    group.is_occupied = true;

    for (u32 i = 0; i < bufferNum; i++) {
        const uintptr_t address = reinterpret_cast<uintptr_t>(addresses[i]);
        port->buffer_slots[startIndex + i] = VideoOutBuffer{
            .group_index = group_index,
            .address_left = address,
            .address_right = 0,
        };

        // Reset flip label also when registering buffer
        port->buffer_labels[startIndex + i] = 0;
        port->pending_flips[startIndex + i] = 0;
        port->SignalVoLabel();

        presenter->RegisterVideoOutSurface(group, address);
        LOG_INFO(Lib_VideoOut, "buffers[{}] = {:#x}", i + startIndex, address);
    }

    return group_index;
}

int VideoOutDriver::UnregisterBuffers(VideoOutPort* port, s32 attributeIndex) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    auto& group = port->groups[attributeIndex];
    group.is_occupied = false;

    for (auto& buffer : port->buffer_slots) {
        if (buffer.group_index != attributeIndex) {
            continue;
        }
        buffer.group_index = -1;
    }

    return ORBIS_OK;
}

int VideoOutDriver::ChangeBufferAttribute(VideoOutPort* port, s32 attributeIndex,
                                          const BufferAttribute* attribute) {
    if (attributeIndex >= MaxDisplayBufferGroups || !port->groups[attributeIndex].is_occupied) {
        LOG_ERROR(Lib_VideoOut, "Invalid attribute index {}", attributeIndex);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }

    if (attribute->reserved0 != 0 || attribute->reserved1 != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid reserved members");
        return ORBIS_VIDEO_OUT_ERROR_INVALID_VALUE;
    }
    if (attribute->aspect_ratio != 0) {
        LOG_ERROR(Lib_VideoOut, "Invalid aspect ratio = {}", attribute->aspect_ratio);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_ASPECT_RATIO;
    }
    if (attribute->width > attribute->pitch_in_pixel) {
        LOG_ERROR(Lib_VideoOut, "Buffer width {} is larger than pitch {}", attribute->width,
                  attribute->pitch_in_pixel);
        return ORBIS_VIDEO_OUT_ERROR_INVALID_PITCH;
    }
    if (attribute->tiling_mode < TilingMode::Tile || attribute->tiling_mode > TilingMode::Linear) {
        LOG_ERROR(Lib_VideoOut, "Invalid tilingMode = {}",
                  static_cast<u32>(attribute->tiling_mode));
        return ORBIS_VIDEO_OUT_ERROR_INVALID_TILING_MODE;
    }

    LOG_INFO(Lib_VideoOut,
             "attributeIndex = {}, pixelFormat = {}, aspectRatio = {}, "
             "tilingMode = {}, width = {}, height = {}, pitchInPixel = {}, option = {:#x}",
             attributeIndex, GetPixelFormatString(attribute->pixel_format), attribute->aspect_ratio,
             static_cast<u32>(attribute->tiling_mode), attribute->width, attribute->height,
             attribute->pitch_in_pixel, attribute->option);

    std::unique_lock lock{port->port_mutex};
    std::memcpy(&port->groups[attributeIndex].attrib, attribute, sizeof(BufferAttribute));
    return 0;
}

void VideoOutDriver::Flip(const Request& req) {
    if (!req.presented) {
        // Update HDR status before presenting.
        presenter->SetHDR(req.port->is_hdr);

        // Present the frame.
        presenter->Present(req.frame);
        Common::InputLatency::OnPresented(req.latency_serial, presenter->GetLastPresentId());
    }

    // Update flip status.
    auto* port = req.port;
    port->CompleteFlip(req.index);
    if (CrossCrease::Desync::armed.load(std::memory_order_relaxed)) {
        CrossCrease::Desync::Frame();
    }

    {
        std::unique_lock lock{port->port_mutex};
        auto& flip_status = port->flip_status;
        flip_status.count++;
        flip_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
        flip_status.tsc = Libraries::Kernel::sceKernelReadTsc();
        flip_status.flip_arg = req.flip_arg;
        flip_status.current_buffer = req.index;
        --flip_status.flip_pending_num;
    }

    // Trigger flip events for the port.
    for (auto event : port->flip_events) {
        auto equeue = Kernel::GetEqueue(event);
        if (equeue != nullptr) {
            equeue->TriggerEvent(
                static_cast<u64>(OrbisVideoOutInternalEventId::Flip),
                Kernel::OrbisKernelEvent::Filter::VideoOut,
                reinterpret_cast<void*>(static_cast<u64>(OrbisVideoOutInternalEventId::Flip) |
                                        (req.flip_arg << 16)));
        }
    }
}

void VideoOutDriver::DrawBlankFrame() {
    const auto empty_frame = presenter->PrepareBlankFrame(true);
    presenter->Present(empty_frame, false, false);
}

void VideoOutDriver::DrawLastFrame() {
    const auto frame = presenter->PrepareLastFrame();
    if (frame != nullptr) {
        presenter->Present(frame, true);
    }
}

bool VideoOutDriver::SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg,
                                bool is_eop /*= false*/) {
    {
        std::unique_lock lock{port->port_mutex};
        if (!is_eop && index != -1 && port->flip_status.flip_pending_num > 16) {
            LOG_ERROR(Lib_VideoOut, "Flip queue is full");
            return false;
        }

        if (is_eop) {
            --port->flip_status.gc_queue_num;
        } else {
            if (index != -1) {
                port->QueueFlip(index, false);
            }
            ++port->flip_status.flip_pending_num;
            port->flip_status.submit_tsc = Libraries::Kernel::sceKernelReadTsc();
            Common::InputLatency::OnGuestFlip();
        }
    }

    if (!is_eop) {
        // Non EOP flips can arrive from any thread so ask GPU thread to perform them
        liverpool->SendCommand([=, this]() { SubmitFlipInternal(port, index, flip_arg, is_eop); });
    } else {
        SubmitFlipInternal(port, index, flip_arg, is_eop);
    }

    return true;
}

void VideoOutDriver::SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop) {
    Vulkan::Frame* frame;
    if (index == -1) {
        frame = presenter->PrepareBlankFrame(false);
    } else {
        const auto& buffer = port->buffer_slots[index];
        ASSERT_MSG(buffer.group_index >= 0, "Trying to flip an unregistered buffer!");
        const auto& group = port->groups[buffer.group_index];
        frame = presenter->PrepareFrame(group, buffer.address_left);
    }

    std::scoped_lock lock{mutex};
    requests.push_back({
        .frame = frame,
        .port = port,
        .flip_arg = flip_arg,
        .index = index,
        .eop = is_eop,
        .latency_serial = Common::InputLatency::OnFlipQueued(requests.size()),
        .presented = false,
        .ready_time = std::chrono::steady_clock::now(),
    });
}

namespace {

std::atomic<PresentTiming> present_timing = [] {
    PresentTiming timing = PresentTiming::Paced;
    if (const char* env = std::getenv("SHADPS4_PRESENT_TIMING")) {
        ParsePresentTiming(env, timing);
    }
    return timing;
}();

} // namespace

void SetPresentTiming(PresentTiming timing) {
    present_timing = timing;
    LOG_INFO(Lib_VideoOut, "Present timing: {}", PresentTimingName(timing));
}

PresentTiming GetPresentTiming() {
    return present_timing;
}

std::string_view PresentTimingName(PresentTiming timing) {
    switch (timing) {
    case PresentTiming::Vblank:
        return "vblank";
    case PresentTiming::Ready:
        return "ready";
    case PresentTiming::Paced:
        return "paced";
    }
    return "unknown";
}

bool ParsePresentTiming(std::string_view name, PresentTiming& timing) {
    for (const auto candidate : {PresentTiming::Vblank, PresentTiming::Ready, PresentTiming::Paced}) {
        if (name == PresentTimingName(candidate)) {
            timing = candidate;
            return true;
        }
    }
    return false;
}

// How long after the vblank a frame is presented in Paced timing: just after the time by which
// the host GPU had finished drawing 95 % of recent frames, so frames reach the screen at an even
// rhythm. GPU-done times are used, not the flip's ready time: the guest's EOP arrives once the
// frame is recorded, and the host GPU may still draw it for several milliseconds (NHL 20).
std::chrono::nanoseconds VideoOutDriver::OffsetWindow::Percentile(size_t percent) const {
    if (count == 0) {
        return std::chrono::nanoseconds::zero();
    }
    std::array<std::chrono::nanoseconds, 120> sorted{};
    std::copy_n(values.begin(), count, sorted.begin());
    const auto end = sorted.begin() + count;
    const auto nth = sorted.begin() + std::min(count - 1, (count * percent) / 100);
    std::nth_element(sorted.begin(), nth, end);
    return *nth;
}

std::chrono::nanoseconds VideoOutDriver::PacedPresentOffset() const {
    if (drawn_offsets.count < 30) {
        return std::chrono::nanoseconds::zero();
    }
    return drawn_offsets.Percentile(95) + std::chrono::microseconds(500);
}

// Presents flipped frames before the vblank that completes their flip (Ready and Paced timing).
// The present thread is the only consumer of `requests`, so a request stays in place while it is
// presented outside the lock.
std::chrono::steady_clock::time_point VideoOutDriver::PresentReadyFrames(PresentTiming timing) {
    while (true) {
        Request* request = nullptr;
        {
            std::scoped_lock lock{mutex};
            for (auto& queued : requests) {
                if (!queued.presented) {
                    request = &queued;
                    break;
                }
            }
        }
        if (request == nullptr) {
            return {};
        }
        if (timing == PresentTiming::Paced) {
            const auto now = std::chrono::steady_clock::now();
            if (request->drawn_time == std::chrono::steady_clock::time_point{}) {
                if (!presenter->IsFrameDrawn(request->frame)) {
                    return {};
                }
                request->drawn_time = now;
                if (request->drawn_time >= last_vblank) {
                    drawn_offsets.Add(request->drawn_time - last_vblank);
                }
                if (request->ready_time >= last_vblank) {
                    handover_offsets.Add(request->ready_time - last_vblank);
                }
            }
            if (request->drawn_time >= last_vblank) {
                const auto target = last_vblank + PacedPresentOffset();
                if (now < target) {
                    return target;
                }
            }
        }
        presenter->SetHDR(request->port->is_hdr);
        presenter->Present(request->frame);
        Common::InputLatency::OnPresented(request->latency_serial, presenter->GetLastPresentId());
        request->presented = true;
    }
}

void VideoOutDriver::PresentThread(std::stop_token token) {
    const std::chrono::nanoseconds vblank_period(1000000000 /
                                                 EmulatorSettings.GetVblankFrequency());

    Common::SetCurrentThreadName("shadPS4:PresentThread");
    Common::SetCurrentThreadRealtime(vblank_period);

    Common::AccurateTimer timer{vblank_period};
    const bool high_refresh = EmulatorSettings.GetVblankFrequency() == 120;
    const bool match60 = EmulatorSettings.GetVblankFrequency() == 60;
    int requested_rate = 0;
    int effective_rate = 0;
    const char* frame_stats_env = std::getenv("SHADPS4_LOG_FRAME_STATS");
    const bool log_frame_stats = frame_stats_env && std::string_view{frame_stats_env} == "1";
    auto last_flip = std::chrono::steady_clock::time_point{};
    double sample_ms = 0.0;
    double shortest_ms = std::numeric_limits<double>::max();
    double longest_ms = 0.0;
    u32 sample_frames = 0;
    u32 sample_empty_slots = 0;
    u32 sample_timer_waits = 0;
    u32 sample_long_paced_waits = 0;
    u32 sample_paced_wakes = 0;
    u32 sample_recovered_flips = 0;
    std::chrono::nanoseconds sample_paced_lateness{};
    u32 sample_late_frames = 0;
    u32 sample_overruns = 0;
    std::vector<double> intervals;
    if (log_frame_stats) {
        intervals.reserve(128);
    }
    double worst_wakeup_ms = 0.0;
    double worst_present_ms = 0.0;

    const auto receive_request = [this] -> Request {
        std::scoped_lock lk{mutex};
        if (!requests.empty()) {
            const auto request = requests.front();
            requests.pop_front();
            return request;
        }
        return {};
    };

    LOG_INFO(Lib_VideoOut, "Present timing: {}", PresentTimingName(GetPresentTiming()));
    u32 ticks_since_timing_log = 0;
    PresentTiming timing = GetPresentTiming();
    const auto complete_flip = [&](const Request& request) {
        const auto present_start = log_frame_stats
                                       ? std::chrono::steady_clock::now()
                                       : std::chrono::steady_clock::time_point{};
        Flip(request);
        FRAME_END;
        if (log_frame_stats) {
            const auto now = std::chrono::steady_clock::now();
            worst_present_ms = std::max(
                worst_present_ms,
                std::chrono::duration<double, std::milli>(now - present_start).count());
            if (last_flip != std::chrono::steady_clock::time_point{}) {
                const double frame_ms =
                    std::chrono::duration<double, std::milli>(now - last_flip).count();
                sample_ms += frame_ms;
                shortest_ms = std::min(shortest_ms, frame_ms);
                longest_ms = std::max(longest_ms, frame_ms);
                ++sample_frames;
                const double target_ms = std::chrono::duration<double, std::milli>(
                                             vblank_period * (effective_rate + 1))
                                             .count();
                sample_late_frames += frame_ms > target_ms * 1.5;
                sample_overruns += frame_ms > target_ms + 1.0;
                intervals.push_back(frame_ms);
                if (sample_ms >= 1000.0) {
                    static Vulkan::Scheduler::RecordingStats last_recording{};
                    const auto recording = presenter->GetRecordingStats();
                    const u64 recording_syncs = recording.syncs - last_recording.syncs;
                    const u64 recorded_commands =
                        recording.commands - last_recording.commands;
                    const u64 direct_recordings = recording.direct - last_recording.direct;
                    last_recording = recording;
                    const auto p95 = intervals.begin() + (intervals.size() * 95 - 1) / 100;
                    std::nth_element(intervals.begin(), p95, intervals.end());
                    LOG_INFO(
                        Lib_VideoOut,
                        "Frame stats: frames={} elapsed_ms={:.3f} fps={:.2f} "
                        "min_ms={:.3f} max_ms={:.3f} at_ms={:.3f} flip_rate={} "
                        "late_frames={} empty_slots={} wakeup_max_ms={:.3f} "
                        "present_max_ms={:.3f} recording_syncs={} recorded_commands={} "
                        "direct_recordings={} timer_waits={} long_paced_waits={} "
                        "paced_wakes={} paced_late_us={} requested_rate={} recovered_flips={} "
                        "p95_ms={:.3f} over_target_1ms={}",
                        sample_frames, sample_ms, sample_frames * 1000.0 / sample_ms,
                        shortest_ms, longest_ms,
                        std::chrono::duration<double, std::milli>(now.time_since_epoch())
                            .count(),
                        effective_rate, sample_late_frames, sample_empty_slots,
                        worst_wakeup_ms, worst_present_ms, recording_syncs,
                        recorded_commands, direct_recordings, sample_timer_waits,
                        sample_long_paced_waits, sample_paced_wakes,
                        std::chrono::duration_cast<std::chrono::microseconds>(sample_paced_lateness)
                            .count(),
                        requested_rate, sample_recovered_flips, *p95, sample_overruns);
                    intervals.clear();
                    sample_overruns = 0;
                    sample_ms = 0.0;
                    shortest_ms = std::numeric_limits<double>::max();
                    longest_ms = 0.0;
                    sample_frames = 0;
                    sample_late_frames = 0;
                    sample_empty_slots = 0;
                    sample_timer_waits = 0;
                    sample_long_paced_waits = 0;
                    sample_paced_wakes = 0;
                    sample_recovered_flips = 0;
                    sample_paced_lateness = {};
                    worst_wakeup_ms = 0.0;
                    worst_present_ms = 0.0;
                }
            }
            last_flip = now;
        }
    };
    const char* recover_env = std::getenv("SHADPS4_RECOVER_LATE_FLIPS");
    const bool recover = recover_env && std::string_view{recover_env} == "1" &&
                         EmulatorSettings.GetVblankFrequency() == 120;
    // A missed slot can take one late flip before the next tick. Vblank events stay on the timer.
    bool missed_slot = false;
    bool delayed_slot = false;
    std::chrono::steady_clock::time_point earliest_flip{};
    const auto wait_for_vblank = [&](std::chrono::nanoseconds wait) {
        const auto deadline = std::chrono::steady_clock::now() + wait;
        while (true) {
            std::chrono::steady_clock::time_point target{};
            if (!DebugState.IsGuestThreadsPaused()) {
                const auto check = std::chrono::steady_clock::now();
                if (missed_slot && !delayed_slot &&
                    (check >= (match60 ? deadline : deadline - vblank_period * 2 / 3) ||
                     (!match60 && !recover && main_port.flip_rate.load() != 1) ||
                     (!high_refresh && !CrossCreaseLive::MatchPresentationActive()))) {
                    missed_slot = false;
                }
                if (missed_slot && effective_rate == 0) {
                    if (check < earliest_flip) {
                        target = earliest_flip;
                    } else if (const auto request = receive_request()) {
                        missed_slot = false;
                        if (log_frame_stats) {
                            ++sample_recovered_flips;
                        }
                        complete_flip(request);
                        if (match60) {
                            // Recover throughout the interval without pairing two flips at a tick.
                            earliest_flip = check + vblank_period * 5 / 6;
                        }
                    } else {
                        delayed_slot = false;
                    }
                } else {
                    target = PresentReadyFrames(timing);
                }
            }
            const auto now = std::chrono::steady_clock::now();
            if (now >= deadline) {
                return;
            }
            // Once drawn, the queue head cannot change until this thread presents it.
            constexpr auto poll = std::chrono::microseconds(500);
            const auto wake = std::min(deadline, target == decltype(target){} ? now + poll : target);
            if (wake > now) {
                if (log_frame_stats) {
                    ++sample_timer_waits;
                    sample_long_paced_waits += wake - now > poll;
                }
                Common::AccurateSleep(wake - now, nullptr, false);
                if (log_frame_stats && target > now && target < deadline) {
                    const auto resumed = std::chrono::steady_clock::now();
                    if (resumed >= target) {
                        ++sample_paced_wakes;
                        sample_paced_lateness += resumed - target;
                    }
                }
            }
        }
    };

    while (!token.stop_requested()) {
        timing = GetPresentTiming();
        if (timing == PresentTiming::Vblank && !missed_slot) {
            timer.Start();
        } else {
            timer.Start(wait_for_vblank);
        }
        last_vblank = std::chrono::steady_clock::now();
        if (Common::InputLatency::Enabled() && ++ticks_since_timing_log >= 300) {
            ticks_since_timing_log = 0;
            const auto ms = [](std::chrono::nanoseconds value) {
                return std::chrono::duration<double, std::milli>(value).count();
            };
            LOG_INFO(Lib_VideoOut,
                     "Present timing {}: paced offset {:.2f} ms after the vblank; frames handed "
                     "over p50/p90/p95 {:.2f}/{:.2f}/{:.2f} ms, drawn p50/p90/p95 "
                     "{:.2f}/{:.2f}/{:.2f} ms",
                     PresentTimingName(timing), ms(PacedPresentOffset()),
                     ms(handover_offsets.Percentile(50)), ms(handover_offsets.Percentile(90)),
                     ms(handover_offsets.Percentile(95)), ms(drawn_offsets.Percentile(50)),
                     ms(drawn_offsets.Percentile(90)), ms(drawn_offsets.Percentile(95)));
        }
        if (log_frame_stats) {
            worst_wakeup_ms =
                std::max(worst_wakeup_ms,
                         -std::chrono::duration<double, std::milli>(timer.GetTotalWait()).count());
        }

        missed_slot = false;
        if (DebugState.IsGuestThreadsPaused()) {
            DrawLastFrame();
            timer.End();
            continue;
        }

        // Check if it's time to take a request.
        auto& vblank_status = main_port.vblank_status;
        requested_rate = main_port.flip_rate.load();
        const int rate = requested_rate == 1 &&
                                 (high_refresh || (match60 && CrossCreaseLive::MatchPresentationActive()))
                             ? 0
                             : requested_rate;
        if (effective_rate != rate) {
            effective_rate = rate;
            LOG_INFO(Lib_VideoOut, "Effective rate={} requested={}", rate, requested_rate);
        }
        delayed_slot = match60 && effective_rate == 0 && last_vblank < earliest_flip;
        if (delayed_slot) {
            missed_slot = true;
        } else if (vblank_status.count % (effective_rate + 1) == 0) {
            const auto request = receive_request();
            if (!request) {
                missed_slot = main_port.is_open && effective_rate == 0 &&
                              (recover || requested_rate == 1 ||
                               (match60 && CrossCreaseLive::MatchPresentationActive()));
                if (log_frame_stats && last_flip != std::chrono::steady_clock::time_point{}) {
                    ++sample_empty_slots;
                }
                if (timer.GetTotalWait().count() < 0) { // Dont draw too fast
                    if (!main_port.is_open) {
                        DrawBlankFrame();
                    } else if (ImGui::Core::MustKeepDrawing()) {
                        DrawLastFrame();
                    }
                }
            } else {
                complete_flip(request);
            }
        }

        {
            // Needs lock here as can be concurrently read by `sceVideoOutGetVblankStatus`
            std::scoped_lock lock{main_port.vo_mutex};

            // Trigger flip events for the port
            for (auto event : main_port.vblank_events) {
                auto equeue = Kernel::GetEqueue(event);
                if (equeue != nullptr) {
                    equeue->TriggerEvent(
                        static_cast<u64>(OrbisVideoOutInternalEventId::Vblank),
                        Kernel::OrbisKernelEvent::Filter::VideoOut,
                        reinterpret_cast<void*>(
                            static_cast<u64>(OrbisVideoOutInternalEventId::Vblank) |
                            (vblank_status.count << 16)));
                }
            }

            // Update vblank status
            vblank_status.count++;
            vblank_status.process_time = Libraries::Kernel::sceKernelGetProcessTime();
            vblank_status.tsc = Libraries::Kernel::sceKernelReadTsc();
            main_port.vblank_cv.notify_all();
        }

        timer.End();
    }
}

} // namespace Libraries::VideoOut
