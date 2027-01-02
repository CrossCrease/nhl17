// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <mutex>
#include <vector>

#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/renderer_vulkan/vk_staging_buffer_pool.h"
#include "video_core/texture_cache/image.h"
#include "video_core/texture_cache/types.h"

namespace VideoCore {
class BlitHelper;
} // namespace VideoCore

namespace Vulkan {

class Instance;
class Scheduler;

class Runtime {
public:
    explicit Runtime(const Instance& instance, Scheduler& scheduler);
    ~Runtime() = default;

    const Instance& GetInstance() const {
        return instance;
    }

    StagingBufferPool& GetStagingPool() {
        return staging_pool;
    }

    void TickFrame();

    /// Keeps the memory of an image that is replaced by one of the same size for reuse.
    void KeepSpareImage(VideoCore::UniqueImage&& image);

    bool TakeSpareImage(const vk::ImageCreateInfo& image_ci, VideoCore::UniqueImage& image);

    void CopyBuffer(const VideoCore::Buffer* src, const VideoCore::Buffer* dst,
                    std::span<const vk::BufferCopy> copies);

    void FillBuffer(const VideoCore::Buffer* dst, u64 offset, u64 size, u32 value);

    void InlineData(VideoCore::Buffer* dst, u64 offset, u32 value);

    bool Transit(VideoCore::Image* image, vk::ImageLayout dst_layout,
                 vk::PipelineStageFlags2 dst_stage, vk::AccessFlags2 dst_access,
                 std::optional<VideoCore::SubresourceRange> subres_range = {});

    void UploadImage(VideoCore::Image* dst, const VideoCore::Buffer* src,
                     std::span<const vk::BufferImageCopy> upload_copies);
    void DownloadImage(VideoCore::Image* src, const VideoCore::Buffer* dst,
                       std::span<const vk::BufferImageCopy> download_copies);

    void CopyImage(VideoCore::Image* src, VideoCore::Image* dst);
    void CopyImageWithBuffer(VideoCore::Image* src, VideoCore::Image* dst);
    void CopyMip(VideoCore::Image* src, VideoCore::Image* dst, u32 mip, u32 slice);

    void CopyColorAndDepth(VideoCore::Image* src, VideoCore::Image* dst);

    void CopyDepthStencil(VideoCore::Image* src, VideoCore::Image* dst,
                          const VideoCore::SubresourceRange& sub_range);

    void ResolveImage(VideoCore::Image* src, VideoCore::Image* dst,
                      const VideoCore::SubresourceRange& src_range,
                      const VideoCore::SubresourceRange& dst_range);
    void ClearImage(VideoCore::Image* dst, const VideoCore::SubresourceRange& range,
                    const vk::ClearValue& clear_value);

    void SetBackingSamples(VideoCore::Image* image, u32 num_samples, bool copy_backing = true);

    void AccessBuffer(const VideoCore::Buffer* handle, u64 offset, u64 size,
                      vk::PipelineStageFlags2 src_stage, vk::AccessFlags2 src_access);

    bool IsBufferAccessed(const VideoCore::Buffer* handle, u64 offset, u64 size,
                          bool check_read_access = false);

    void FlushBarriers();

private:
    void MakeCurrent(const VideoCore::Buffer* handle);
    void ConvertDepthBuffer(const VideoCore::Buffer* src, u64 src_offset,
                            const VideoCore::Buffer* dst, u64 dst_offset, u32 count,
                            vk::Format host_format, bool pack_depth);

private:
    const Instance& instance;
    Scheduler& scheduler;
    std::unique_ptr<VideoCore::BlitHelper> blit_helper;
    StagingBufferPool staging_pool;
    struct SpareImage {
        VideoCore::UniqueImage image;
        u64 frame;
    };
    std::vector<SpareImage> spare_images;
    std::mutex spare_images_mutex;
    u64 frame{};
    vk::UniqueDescriptorSetLayout depth_convert_set_layout;
    vk::UniquePipelineLayout depth_convert_layout;
    vk::UniquePipeline depth_convert_pipeline;
    struct BufferBarriers {
        const VideoCore::Buffer* handle;
        using AccessList = IntervalList<Interval>;
        struct ReadRanges {
            static constexpr size_t MaxPending = 4096;
            std::vector<Interval> ranges;
            AccessList overflow;
            Interval bounds{~0ULL, 0};

            void Add(Interval range) {
                if (range.start >= range.end) {
                    return;
                }
                bounds.start = std::min(bounds.start, range.start);
                bounds.end = std::max(bounds.end, range.end);
                if (!ranges.empty()) {
                    auto& last = ranges.back();
                    if (range.start <= last.end && range.end >= last.start) {
                        last.start = std::min(last.start, range.start);
                        last.end = std::max(last.end, range.end);
                        return;
                    }
                }
                if (ranges.size() < MaxPending) {
                    ranges.push_back(range);
                } else {
                    overflow.Add(range);
                }
            }

            bool Overlaps(u64 start, u64 end) const {
                if (end <= bounds.start || start >= bounds.end || start >= end) {
                    return false;
                }
                if (overflow.Overlaps(start, end)) {
                    return true;
                }
                return std::ranges::any_of(ranges, [=](Interval range) {
                    return range.start < end && start < range.end;
                });
            }

            void Clear() {
                ranges.clear();
                overflow.Clear();
                bounds = {~0ULL, 0};
            }
        };
        ReadRanges read_ranges;
        AccessList write_ranges;
    };
    BufferBarriers* resource{};
    /// The first num_resources entries are in use; the rest keep their allocations for reuse.
    std::vector<BufferBarriers> resources;
    u32 num_resources{};
    VideoCore::Image::Barriers image_barriers;
    vk::MemoryBarrier2 memory_barrier{};
};

} // namespace Vulkan
