// SPDX-FileCopyrightText: Copyright 2024 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <array>
#include <atomic>
#include <deque>
#include <map>
#include <memory>
#include <mutex>
#include <unordered_map>
#include <boost/container/small_vector.hpp>

#include "common/enum.h"
#include "common/interval_set.h"
#include "common/types.h"
#include "video_core/buffer_cache/buffer.h"
#include "video_core/buffer_cache/fault_manager.h"
#include "video_core/buffer_cache/range_set.h"
#include "video_core/texture_cache/image.h"

namespace AmdGpu {
struct Liverpool;
}

namespace Core {
class MemoryManager;
}

namespace Vulkan {
class GraphicsPipeline;
class Scheduler;
struct SubmitInfo;
class Runtime;
class StagingBufferPool;
struct StagingBufferRef;
} // namespace Vulkan

namespace VideoCore {

class TextureCache;
class MemoryTracker;
class PageManager;

enum class ObtainBufferFlags {
    None = 0,
    IsWritten = 1 << 0,
    IsTexelBuffer = 1 << 1,
    IgnoreStreamBuffer = 1 << 2,
    InvalidateTextureCache = 1 << 3,
};
DECLARE_ENUM_FLAG_OPERATORS(ObtainBufferFlags)

class BufferCache {
    static constexpr u64 ADDRESS_SPACE_BITS = 40;
    static constexpr u64 ARENA_PAGE_BITS = 32;
    static constexpr u64 ARENA_PAGE_SIZE = u64{1} << ARENA_PAGE_BITS;
    static constexpr u64 NUM_ARENA_PAGES = u64{1} << (ADDRESS_SPACE_BITS - ARENA_PAGE_BITS);
    static constexpr u64 MIN_BLOCK_SIZE = 16_KB;
    static constexpr u64 STREAM_THRESHOLD = 16_KB;

public:
    explicit BufferCache(const Vulkan::Instance& instance, Vulkan::Scheduler& scheduler,
                         Vulkan::Runtime& runtime, AmdGpu::Liverpool* liverpool,
                         TextureCache& texture_cache, PageManager& tracker);
    ~BufferCache();

    /// Returns a pointer to GDS device local buffer.
    [[nodiscard]] const Buffer* GetGdsBuffer() const noexcept {
        return &gds_buffer;
    }

    [[nodiscard]] const Buffer* GetNullIndexBuffer() const noexcept {
        return null_index_buffer.get();
    }

    /// Retrieves the device local BDA page table buffer.
    [[nodiscard]] Buffer* GetBdaPageTableBuffer() noexcept {
        EnsureDmaResources();
        return bda_pagetable_buffer.get();
    }

    /// Retrieves the fault buffer.
    [[nodiscard]] Buffer* GetFaultBuffer() noexcept {
        EnsureDmaResources();
        return fault_manager->GetFaultBuffer();
    }

    /// Returns minimum granularity of a sparse memory bind.
    u32 GetSparsePageShift() const noexcept {
        return block_shift;
    }

    void TickFrame();

    /// Invalidates any buffer in the logical page range.
    void InvalidateMemory(VAddr device_addr, u64 size, bool assume_locks = false);

    /// Unmark a region as modified from the GPU.
    void UnmarkRegionAsGpuModified(VAddr device_addr, u64 size, bool is_write = false);

    /// Flushes any GPU modified buffer in the logical page range back to CPU memory.
    void ReadMemory(VAddr device_addr, u64 size, bool is_write = false, bool async = false,
                    bool assume_locks = false);

    /// Flushes GPU modified ranges of the uncovered part of the edge pages of an image.
    void ReadEdgeImagePages(const Image& image);

    /// Finds a buffer for the specified region.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBuffer(
        VAddr device_addr, u32 size, ObtainBufferFlags flags = ObtainBufferFlags::None);

    /// Attempts to obtain a buffer without modifying the cache contents.
    [[nodiscard]] std::pair<const Buffer*, u64> ObtainBufferForImage(VAddr device_addr, u32 size);

    /// Return true when a region is modified from the CPU
    [[nodiscard]] bool IsRegionCpuModified(VAddr addr, size_t size);

    /// Return true when a region is modified from the GPU
    [[nodiscard]] bool IsRegionGpuModified(VAddr addr, size_t size);

    /// Returns true when the GPU wrote bytes of the range, not only bytes of its pages.
    [[nodiscard]] bool HasGpuData(VAddr addr, size_t size) const;

    /// Mark region as modified from the GPU
    void MarkRegionAsGpuModified(VAddr addr, size_t size);

    /// Synchronizes all buffers needed for DMA.
    void SynchronizeDmaBuffers();

    /// Commits pending sparse buffer memory binds. Must be called before every scheduler submit.
    void SubmitPendingArenaBinds(Vulkan::SubmitInfo& info, u64 completion_tick);

    /// Notes that the GPU commands using the buffers obtained for writing so far are recorded
    /// in the current command buffer. Call after recording each draw, dispatch, fill or copy.
    void SealGpuWrites();

    /// Copies readback pages written in the command buffer being submitted to host memory.
    /// Must be called from the scheduler's submit callback, before the barriers are flushed.
    void RecordReadbackSnapshots();

    /// Returns true when readback pages were written in the current command buffer.
    [[nodiscard]] bool HasPendingReadbackSnapshots();

    /// Writes the GPU data of late pages whose snapshot is done to guest memory.
    void CompleteLatePages();

    /// Call where the guest can learn that the GPU is done with earlier commands, or after
    /// writing guest memory: from then on guest memory read for earlier draws may have changed.
    void InvalidateStreamCopies() {
        ++stream_epoch;
    }

private:
    struct ArenaBinds {
        const Buffer* arena;
        boost::container::small_vector<vk::SparseMemoryBind, 32> binds;
    };

    ArenaBinds* BindsForArena(const Buffer* arena) {
        auto it = std::ranges::find(pending_binds, arena, &ArenaBinds::arena);
        if (it != pending_binds.end()) {
            return std::addressof(*it);
        }
        return &pending_binds.emplace_back(arena);
    }

    const Buffer* GetArena(u64 first_block, u64 last_block);

    vk::DeviceMemory AllocateArenaMemory(u64 size, u64& offset);
    void EnsureDmaResources();
    void UploadPageTable(const auto& ranges, u64 resident_blocks);
    void EnsureResident(const Buffer* arena, u64 first_block, u64 last_block);

    void DownloadMemory(const Buffer* arena, VAddr device_addr, u64 size, bool async);

    /// Readback pages: pages the guest accesses after the GPU wrote them. When the GPU writes such
    /// a page, a copy of it is recorded at the end of that command buffer, so a later guest access
    /// can take the GPU data from host memory instead of waiting for the whole GPU queue.
    enum class ReadbackState : u8 {
        Invalid,     ///< No snapshot holds the latest GPU data.
        Unsealed,    ///< Written by a GPU command that is not recorded yet.
        Pending,     ///< Written in the current command buffer; copied when it is submitted.
        Snapshotted, ///< The snapshot slot holds the latest GPU data once snapshot_tick is done.
    };
    struct ReadbackPage {
        u32 slot;
        ReadbackState state;
        u32 last_fault_frame;
        bool guest_uses_gpu_data;
        u8 faults_beside_gpu_data;
        u64 snapshot_tick;
    };

    void NoteGpuWrite(VAddr device_addr, u64 size);

    /// Makes a page with GPU data a readback page and returns true if it was none. With copy_now
    /// the next submission copies it: every GPU write to the page must be recorded by then.
    bool AdoptReadbackPage(VAddr page_addr, bool copy_now);

    /// Pages picked to serve a guest read or write fault from snapshots.
    struct SnapshotRead {
        struct Page {
            VAddr addr;
            u32 slot;
            u64 snapshot_tick;
        };
        boost::container::small_vector<Page, 8> pages;
        u64 tick{};
    };

    /// GPU thread: picks the snapshots that serve a write fault. Returns false when the exact
    /// path is needed.
    bool PrepareSnapshotRead(VAddr device_addr, VAddr window_start, VAddr window_end,
                             SnapshotRead& read);

    /// Any thread: waits until the GPU has copied the snapshots.
    void WaitSnapshotRead(const SnapshotRead& read);

    /// GPU thread: writes the snapshots of the pages that are still GPU modified to guest memory
    /// and marks them as no longer GPU modified. Writing here, where faults are served one at a
    /// time, keeps a snapshot from landing after another fault served the page and the guest
    /// wrote it. Returns false when the faulting page was not served.
    bool CommitSnapshotRead(const SnapshotRead& read, VAddr page_addr);

    /// A page handed back to the guest before its snapshot was done, because the guest wrote
    /// beside the bytes the GPU wrote. Until the snapshot is done those bytes are valid in the
    /// arena only: 'ranges' are kept out of uploads and are read from the arena, and 'before'
    /// tells which of them the guest has written over since.
    struct LatePage {
        u32 slot;
        boost::container::small_vector<std::pair<u32, u32>, 2> ranges;
        std::array<u8, 4096> before;
    };

    /// GPU thread: hands the faulting page of a write fault back without waiting for its
    /// snapshot. Returns false when the fault has to wait.
    bool DeferSnapshotRead(VAddr device_addr, u64 size, bool is_write);

    void DropOverwrittenLateRanges(VAddr page_addr, LatePage& page);

    /// Writes the GPU's bytes of a late page to guest memory once its snapshot is done. Returns
    /// false when the snapshot is not done and 'wait' is not set.
    bool MergeLatePage(VAddr page_addr, LatePage& page, bool wait);

    /// Waits for the snapshot of a late page the guest accesses inside the GPU's bytes.
    void SettleLatePage(VAddr device_addr, u64 size);

    /// Makes the GPU's bytes of late pages GPU modified again when the GPU writes those pages.
    void ReturnLatePages(VAddr device_addr, u64 size);

    [[nodiscard]] bool HasLateRanges(VAddr device_addr, u64 size) const;

    /// Shortens a range that is about to be uploaded by its first and last page where the
    /// range covers only GPU bytes of a late page there, so reading those bytes from the arena
    /// does not upload the CPU data beside them. Returns false when nothing is left.
    bool SkipLateEdges(VAddr& start_addr, VAddr& end_addr) const;

    /// Calls func(address, size) for the parts of a range that are not GPU bytes of a late page.
    void ForEachSettledRange(VAddr device_addr, u64 size, auto&& func);

    bool SynchronizeMemory(const Buffer* arena, VAddr device_addr, u32 size, bool is_written,
                           bool is_texel_buffer);

    bool SynchronizeMemoryFromImage(const Buffer* arena, VAddr device_addr, u32 size);

    /// A page the guest rewrites every frame, kept unprotected: its last uploaded contents.
    struct HotPage {
        std::array<u8, 4096> data;
        u32 last_change_frame;
        u32 last_check_frame;
        const Buffer* owner;
    };

    /// Compares a hot page with its last upload; returns the page to upload if it changed, and
    /// clears keep_hot once it has not changed for a while so it is protected again.
    const HotPage* CheckHotPage(const Buffer* owner, VAddr page_addr, bool fresh,
                                bool& keep_hot);

    const Vulkan::Instance& instance;
    Vulkan::Scheduler& scheduler;
    Vulkan::Runtime& runtime;
    Vulkan::StagingBufferPool& staging_pool;
    AmdGpu::Liverpool* liverpool;
    Core::MemoryManager* memory;
    TextureCache& texture_cache;
    std::unique_ptr<MemoryTracker> memory_tracker;

    Buffer gds_buffer;
    std::unique_ptr<Buffer> null_index_buffer;
    RangeSet gpu_modified_ranges;
    std::mutex readback_mutex;
    std::map<VAddr, ReadbackPage> readback_pages;
    std::atomic<size_t> num_readback_pages{};
    std::vector<VAddr> readback_unsealed;
    std::vector<VAddr> readback_pending;
    std::vector<u32> readback_free_slots;
    std::unique_ptr<Buffer> readback_snapshots;
    u32 readback_submits{};
    std::map<VAddr, LatePage> late_pages;

    /// Guest ranges copied to the stream buffer in the current command buffer. Draws that read
    /// the same range before the guest can have changed it share one copy.
    struct StreamCopy {
        VAddr addr;
        u64 offset;
        const Buffer* buffer;
        u64 tick;
        u32 size;
        u32 epoch;
    };
    static constexpr u32 StreamCopyBits = 12;
    std::array<StreamCopy, 1 << StreamCopyBits> stream_copies{};
    u32 stream_epoch{1};

    std::unique_ptr<FaultManager> fault_manager;
    std::unique_ptr<Buffer> bda_pagetable_buffer;
    bool fault_process_pending{};
    std::mutex hot_pages_mutex;
    std::unordered_map<VAddr, std::unique_ptr<HotPage>> hot_pages;

    std::array<const Buffer*, NUM_ARENA_PAGES> address_space{};
    std::vector<vk::UniqueDeviceMemory> arena_allocations;
    vk::DeviceMemory arena_chunk{};
    u64 arena_chunk_used{};
    std::deque<Buffer> arenas;
    std::vector<ArenaBinds> pending_binds;
    struct BindSignal {
        vk::UniqueSemaphore semaphore;
        u64 completion_tick;
    };
    std::deque<BindSignal> bind_signals;

    struct Backing : public Interval {
        vk::DeviceMemory memory;
        u64 offset;
        const Buffer* arena;
        constexpr bool CanMergeWith(const Backing& other) const noexcept {
            return arena == other.arena && memory == other.memory &&
                   offset + (end - start) == other.offset;
        }
        constexpr Backing SubRange(u64 a, u64 b) const noexcept {
            return {{a, b}, memory, offset + (a - start), arena};
        }
    };
    IntervalList<Backing> resident_ranges;
    std::array<Interval, 256> recent_resident_ranges{};

    u32 arena_memory_type_index{};
    u32 block_size{};
    u32 block_shift{};
    u32 blocks_per_arena_page{};
    u32 blocks_per_arena_page_shift{};
};

} // namespace VideoCore
