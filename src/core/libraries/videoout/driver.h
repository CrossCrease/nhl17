// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/assert.h"
#include "common/debug.h"
#include "common/polyfill_thread.h"
#include "core/libraries/videoout/video_out.h"

#include <array>
#include <atomic>
#include <chrono>
#include <condition_variable>
#include <deque>
#include <mutex>
#include <string_view>

namespace Vulkan {
struct Frame;
}

namespace Libraries::VideoOut {

/// When a flipped frame is presented on the host. The game always sees the flip complete at the
/// emulated vblank; only the host present moves.
enum class PresentTiming {
    Vblank, ///< At the emulated vblank that completes the flip.
    Ready,  ///< As soon as the GPU thread has prepared the frame.
    Paced,  ///< At a steady point after the vblank, just after most frames are ready.
};

void SetPresentTiming(PresentTiming timing);
PresentTiming GetPresentTiming();
std::string_view PresentTimingName(PresentTiming timing);
bool ParsePresentTiming(std::string_view name, PresentTiming& timing);

struct VideoOutPort {
    SceVideoOutResolutionStatus resolution;
    std::array<VideoOutBuffer, MaxDisplayBuffers> buffer_slots;
    std::array<u64, MaxDisplayBuffers> buffer_labels; // should be contiguous in memory
    static_assert(sizeof(buffer_labels[0]) == 8u);
    std::array<BufferAttributeGroup, MaxDisplayBufferGroups> groups;
    FlipStatus flip_status;
    SceVideoOutVblankStatus vblank_status;
    std::vector<Kernel::OrbisKernelEqueue> flip_events;
    std::vector<Kernel::OrbisKernelEqueue> vblank_events;
    std::mutex vo_mutex;
    std::mutex port_mutex;
    std::condition_variable vo_cv;
    std::condition_variable vblank_cv;
    std::atomic<int> flip_rate{0};
    int prev_index = -1;
    std::array<u32, MaxDisplayBuffers> pending_flips{};
    bool is_open = false;
    bool is_hdr = false;

    s32 FindFreeGroup() const {
        s32 index = 0;
        while (index < groups.size() && groups[index].is_occupied) {
            index++;
        }
        return index;
    }

    bool IsVoLabel(const u64* address) const {
        const u64* start = &buffer_labels[0];
        const u64* end = &buffer_labels[MaxDisplayBuffers - 1];
        return address >= start && address <= end;
    }

    void QueueFlip(u32 index, bool lock_label) {
        std::scoped_lock lk{vo_mutex};
        ++pending_flips[index];
        if (lock_label) {
            buffer_labels[index] = 1;
        }
    }

    void CompleteFlip(s32 index) {
        std::scoped_lock lk{vo_mutex};
        if (index != -1) {
            ASSERT(pending_flips[index] != 0);
            --pending_flips[index];
        }
        if (prev_index != -1 && prev_index != index && pending_flips[prev_index] == 0) {
            buffer_labels[prev_index] = 0;
            vo_cv.notify_one();
        }
        prev_index = index;
    }

    void WaitVoLabel(auto&& pred) {
        std::unique_lock lk{vo_mutex};
        vo_cv.wait(lk, pred);
    }

    void SignalVoLabel() {
        std::scoped_lock lk{vo_mutex};
        vo_cv.notify_one();
    }

    [[nodiscard]] int NumRegisteredBuffers() const {
        return std::count_if(buffer_slots.cbegin(), buffer_slots.cend(),
                             [](auto& buffer) { return buffer.group_index != -1; });
    }
};

struct ServiceThreadParams {
    u32 unknown;
    bool set_priority;
    u32 priority;
    bool set_affinity;
    u64 affinity;
};

class VideoOutDriver {
public:
    VideoOutDriver(u32 width, u32 height);
    ~VideoOutDriver();

    int Open(const ServiceThreadParams* params);
    void Close(s32 handle);

    VideoOutPort* GetPort(s32 handle);

    int RegisterBuffers(VideoOutPort* port, s32 startIndex, void* const* addresses, s32 bufferNum,
                        const BufferAttribute* attribute);
    int UnregisterBuffers(VideoOutPort* port, s32 attributeIndex);
    int ChangeBufferAttribute(VideoOutPort* port, s32 bufferIndex,
                              const BufferAttribute* attribute);

    bool SubmitFlip(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop = false);

private:
    struct Request {
        Vulkan::Frame* frame;
        VideoOutPort* port;
        s64 flip_arg;
        s32 index;
        bool eop;
        u64 latency_serial;
        bool presented;
        std::chrono::steady_clock::time_point ready_time;
        // When the present thread first saw the host GPU finished drawing the frame.
        std::chrono::steady_clock::time_point drawn_time{};

        operator bool() const noexcept {
            return frame != nullptr;
        }
    };

    void Flip(const Request& req);
    std::chrono::steady_clock::time_point PresentReadyFrames(PresentTiming timing);
    std::chrono::nanoseconds PacedPresentOffset() const;
    void DrawBlankFrame(); // Video port out not open
    void DrawLastFrame();  // Used when there is no flip request
    void SubmitFlipInternal(VideoOutPort* port, s32 index, s64 flip_arg, bool is_eop = false);
    void PresentThread(std::stop_token token);

    std::mutex mutex;
    VideoOutPort main_port{};
    std::jthread present_thread;
    std::deque<Request> requests;
    std::chrono::steady_clock::time_point last_vblank{};
    // The last 120 offsets after the vblank of some per-frame event.
    struct OffsetWindow {
        std::array<std::chrono::nanoseconds, 120> values{};
        size_t count = 0;
        size_t next = 0;

        void Add(std::chrono::nanoseconds value) {
            values[next] = value;
            next = (next + 1) % values.size();
            count = std::min(count + 1, values.size());
        }
        std::chrono::nanoseconds Percentile(size_t percent) const;
    };
    OffsetWindow drawn_offsets;   // host GPU finished drawing the frame
    OffsetWindow handover_offsets; // guest handed the frame over (EOP)
};

} // namespace Libraries::VideoOut
