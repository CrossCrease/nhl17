// SPDX-FileCopyrightText: Copyright 2025 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/assert.h"
#include "common/debug.h"
#include "video_core/command_profile.h"
#include "common/thread.h"
#include "imgui/renderer/texture_manager.h"
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_scheduler.h"

namespace Vulkan {

std::recursive_mutex Scheduler::submit_mutex;

Scheduler::Scheduler(const Instance& instance, bool threaded_recording)
    : instance{instance}, work_semaphore{instance}, command_pool{instance, &work_semaphore},
      threaded{threaded_recording}, upload_pool{instance, &work_semaphore} {
#if TRACY_GPU_ENABLED
    profiler_scope = reinterpret_cast<tracy::VkCtxScope*>(std::malloc(sizeof(tracy::VkCtxScope)));
#endif
    BeginSession();
    priority_pending_ops_thread =
        std::jthread(std::bind_front(&Scheduler::PriorityPendingOpsThread, this));
    if (threaded) {
        // From here on only the recording thread records into, ends, submits and begins the
        // primary command buffers, and only it uses command_pool.
        recorder_primary = sessions.back().primary;
        chunk = std::make_unique<CommandChunk>();
        recording_thread = std::jthread(std::bind_front(&Scheduler::RecordingThread, this));
    }
}

Scheduler::~Scheduler() {
    if (threaded) {
        SyncRecording();
        recording_thread.request_stop();
        recording_thread.join();
    }
#if TRACY_GPU_ENABLED
    std::free(profiler_scope);
#endif
}

void Scheduler::DispatchChunk() {
    if (chunk->Empty()) {
        return;
    }
    std::unique_ptr<CommandChunk> next;
    {
        std::scoped_lock lk{chunk_mutex};
        chunk_queue.push(std::move(chunk));
        if (!free_chunks.empty()) {
            next = std::move(free_chunks.back());
            free_chunks.pop_back();
        }
    }
    chunk_cv.notify_one();
    ++dispatched_chunks;
    chunk = next ? std::move(next) : std::make_unique<CommandChunk>();
}

void Scheduler::SyncRecording() {
    DispatchChunk();
    const u64 target = dispatched_chunks;
    if (completed_chunks.load(std::memory_order_acquire) >= target) {
        return;
    }
    COMMAND_SCOPE("SyncRecording", recording);
    sync_count.store(sync_count.load(std::memory_order_relaxed) + 1, std::memory_order_relaxed);
    // The recording thread is usually only a few commands behind: spin briefly first.
    for (u32 i = 0; i < 4096; ++i) {
        if (completed_chunks.load(std::memory_order_acquire) >= target) {
            return;
        }
        if ((i & 63) == 63) {
            std::this_thread::yield();
        }
    }
    std::unique_lock lk{done_mutex};
    waiting_for_recording.store(true);
    while (completed_chunks.load() < target) {
        done_cv.wait_for(lk, std::chrono::milliseconds(1));
    }
    waiting_for_recording.store(false);
}

void Scheduler::RecordingThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuCommandRecorder");
    while (true) {
        std::unique_ptr<CommandChunk> work;
        {
            std::unique_lock lk{chunk_mutex};
            chunk_cv.wait(lk, stoken, [this] { return !chunk_queue.empty(); });
            if (chunk_queue.empty()) {
                return; // Stop requested and nothing left to record.
            }
            work = std::move(chunk_queue.front());
            chunk_queue.pop();
        }
        work->Execute(recorder_primary);
        work->Reset();
        {
            std::scoped_lock lk{chunk_mutex};
            free_chunks.push_back(std::move(work));
        }
        completed_chunks.fetch_add(1);
        if (waiting_for_recording.load()) {
            std::scoped_lock lk{done_mutex};
            done_cv.notify_one();
        }
    }
}

void Scheduler::BeginRendering(const RenderState& new_state) {
    if (is_rendering && render_state == new_state) {
        return;
    }
    EndRendering();
    is_rendering = true;
    render_state = new_state;

    Record([render_state = render_state](vk::CommandBuffer cmdbuf) {
    std::array<vk::RenderingAttachmentInfo, 8> color_attachments;
    for (u32 i = 0; i < render_state.num_color_attachments; ++i) {
        const auto& cb = render_state.color_attachments[i];
        color_attachments[i] = vk::RenderingAttachmentInfo{
            .imageView = cb.image_view,
            .imageLayout = cb.image_layout,
            .loadOp = cb.is_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
            .storeOp = vk::AttachmentStoreOp::eStore,
            .clearValue = vk::ClearValue{.color = vk::ClearColorValue{.uint32 = cb.clear_value}},
        };
    }

    const auto& db = render_state.depth_stencil_attachment;
    const vk::RenderingAttachmentInfo depth_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.depth_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue =
            vk::ClearValue{.depthStencil = vk::ClearDepthStencilValue{.depth = std::bit_cast<float>(
                                                                          db.clear_value[0])}},
    };
    const vk::RenderingAttachmentInfo stencil_attachment = {
        .imageView = db.image_view,
        .imageLayout = db.image_layout,
        .loadOp = db.stencil_clear ? vk::AttachmentLoadOp::eClear : vk::AttachmentLoadOp::eLoad,
        .storeOp = vk::AttachmentStoreOp::eStore,
        .clearValue = vk::ClearValue{.depthStencil =
                                         vk::ClearDepthStencilValue{.stencil = db.clear_value[1]}},
    };

    const vk::RenderingInfo rendering_info = {
        .renderArea =
            {
                .offset = {0, 0},
                .extent = {render_state.width, render_state.height},
            },
        .layerCount = render_state.num_layers,
        .colorAttachmentCount = render_state.num_color_attachments,
        .pColorAttachments = color_attachments.data(),
        .pDepthAttachment = db.has_depth ? &depth_attachment : nullptr,
        .pStencilAttachment = db.has_stencil ? &stencil_attachment : nullptr,
    };

    cmdbuf.beginRendering(rendering_info);
    });
}

void Scheduler::EndRendering() {
    if (!is_rendering) {
        return;
    }
    is_rendering = false;
    Record([](vk::CommandBuffer cmdbuf) { cmdbuf.endRendering(); });
}

vk::CommandBuffer Scheduler::UploadCommandBuffer() {
    auto& upload_cmdbuf = sessions.back().upload;
    if (upload_cmdbuf) {
        return upload_cmdbuf;
    }
    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };
    // A pool of its own: the recording thread may be recording into the primary command
    // buffer at the same time, and a pool's command buffers must not be recorded concurrently.
    upload_cmdbuf = upload_pool.Commit();
    Check(upload_cmdbuf.begin(begin_info));
    return upload_cmdbuf;
}

void Scheduler::Flush(SubmitInfo& info) {
    // When flushing, we only send data to the driver; no waiting is necessary.
    SubmitExecution(info);
}

void Scheduler::Flush() {
    SubmitInfo info{};
    Flush(info);
}

void Scheduler::Finish() {
    // When finishing, we need to wait for the submission to have executed on the device.
    const u64 presubmit_tick = CurrentTick();
    SubmitInfo info{};
    SubmitExecution(info);
    Wait(presubmit_tick);
}

void Scheduler::Wait(u64 tick) {
    COMMAND_SCOPE("SchedulerWait", waits);
    if (tick >= work_semaphore.CurrentTick()) {
        // Make sure we are not waiting for the current tick without signalling
        SubmitInfo info{};
        Flush(info);
    }
    work_semaphore.Wait(tick);
}

void Scheduler::PopPendingOperations(bool from_draw) {
    if (from_draw && !has_pending_ops.load(std::memory_order_acquire)) {
        return;
    }
    std::unique_lock lk(pending_ops_mutex);
    // This runs before every draw and dispatch. Ask the driver for the GPU's progress only when
    // an operation is waiting for it: the query is a kernel call on some drivers and goes
    // through a translation layer under Wine/Proton. Code that needs a fresh tick refreshes it.
    if (pending_ops.empty()) {
        return;
    }
    const u64 front_tick = pending_ops.front().gpu_tick;
    if (!work_semaphore.IsFree(front_tick)) {
        if (front_tick >= work_semaphore.CurrentTick()) {
            // Waits for work that has not been submitted yet; the GPU cannot have finished it.
            return;
        }
        if (from_draw && draws_until_refresh != 0) {
            --draws_until_refresh;
            return;
        }
        work_semaphore.Refresh();
        draws_until_refresh = from_draw ? 15 : 0;
    }
    while (!pending_ops.empty() && work_semaphore.IsFree(pending_ops.front().gpu_tick)) {
        pending_ops.front().callback();
        pending_ops.pop();
    }
    if (pending_ops.empty()) {
        has_pending_ops.store(false, std::memory_order_release);
    }
}

void Scheduler::BeginSession() {
    EndSession();

    auto& session = sessions.emplace_back();

    const vk::CommandBufferBeginInfo begin_info = {
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    };
    session.primary = command_pool.Commit();
    Check(session.primary.begin(begin_info));

    // Invalidate dynamic state so it gets applied to the new command buffer.
    dynamic_state.Invalidate();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        static const auto scope_loc =
            GPU_SCOPE_LOCATION("Guest Frame", MarkersPalette::GpuMarkerColor);
        new (profiler_scope) tracy::VkCtxScope{profiler_ctx, &scope_loc, current_cmdbuf, true};
    }
#endif
}

void Scheduler::EndSession() {
    if (sessions.empty()) {
        return;
    }

    if (on_session) {
        on_session();
    }

    const auto& session = sessions.back();
    if (session.upload) {
        Check(session.upload.end());
    }

    EndRendering();
    if (threaded) {
        SyncRecording();
    }
    Check(session.primary.end());
}

void Scheduler::SubmitThreaded(SubmitInfo& info) {
    // The callbacks may wait for the recording thread, which may be waiting for the queue
    // lock to submit earlier work, so they run without holding it.
    const u64 signal_value = work_semaphore.NextTick();
    if (on_submit) {
        on_submit(info, u64{signal_value});
    }
    if (on_session) {
        on_session();
    }
    const vk::CommandBuffer upload = sessions.back().upload;
    if (upload) {
        Check(upload.end());
    }
    EndRendering();
    if (ImGui::Core::TextureManager::HasPending()) {
        // Waits for the queue submission of the previous command buffer.
        std::scoped_lock lk{submit_mutex};
        ImGui::Core::TextureManager::Submit();
    }
    info.AddSignal(work_semaphore.Handle(), signal_value);
    sessions.clear();
    sessions.emplace_back();
    // The next command buffer starts without state.
    dynamic_state.Invalidate();

    // Anything recorded directly is already in the command buffer and the recording thread is
    // idle, so the submission can always go through the queue.
    direct_mode = false;
    Record([this, info, upload, signal_value](vk::CommandBuffer) {
        RecorderSubmit(info, upload, signal_value);
    });
    DispatchChunk();

    PopPendingOperations();
}

void Scheduler::RecorderSubmit(SubmitInfo info, vk::CommandBuffer upload, u64 signal_value) {
    Check(recorder_primary.end());
    std::array<vk::CommandBuffer, 2> cmd_buffers;
    u32 num_cmd_buffers = 0;
    if (upload) {
        cmd_buffers[num_cmd_buffers++] = upload;
    }
    cmd_buffers[num_cmd_buffers++] = recorder_primary;

    std::array<vk::PipelineStageFlags, std::tuple_size_v<decltype(info.wait_semas)>>
        wait_stage_masks;
    wait_stage_masks.fill(vk::PipelineStageFlagBits::eAllCommands);
    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };
    const vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = num_cmd_buffers,
        .pCommandBuffers = cmd_buffers.data(),
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };
    {
        std::scoped_lock lk{submit_mutex};
        const auto submit_result = instance.GetGraphicsQueue().submit(submit_info, info.fence);
        if (submit_result == vk::Result::eErrorDeviceLost) {
            instance.LogDeviceLost("queue submit");
        }
        ASSERT_MSG(submit_result == vk::Result::eSuccess, "Queue submit failed: {}",
                   vk::to_string(submit_result));
    }
    submitted_tick.store(signal_value, std::memory_order_release);
    submitted_tick.notify_all();

    recorder_primary = command_pool.Commit();
    Check(recorder_primary.begin(vk::CommandBufferBeginInfo{
        .flags = vk::CommandBufferUsageFlagBits::eOneTimeSubmit,
    }));
}

void Scheduler::SubmitExecution(SubmitInfo& info) {
    COMMAND_SCOPE("SubmitExecution", submits);
    if (threaded) {
        SubmitThreaded(info);
        return;
    }
    std::scoped_lock lk{submit_mutex};
    const u64 signal_value = work_semaphore.NextTick();

#if TRACY_GPU_ENABLED
    auto* profiler_ctx = instance.GetProfilerContext();
    if (profiler_ctx) {
        profiler_scope->~VkCtxScope();
        TracyVkCollect(profiler_ctx, current_cmdbuf);
    }
#endif

    if (on_submit) {
        on_submit(info, u64{signal_value});
    }

    EndSession();

    std::vector<vk::CommandBuffer> cmd_buffers;
    cmd_buffers.reserve(sessions.size() * 2);

    for (const auto& session : sessions) {
        if (session.upload) {
            cmd_buffers.push_back(session.upload);
        }
        cmd_buffers.push_back(session.primary);
    }
    sessions.clear();

    const vk::Semaphore timeline = work_semaphore.Handle();
    info.AddSignal(timeline, signal_value);

    std::array<vk::PipelineStageFlags, std::tuple_size_v<decltype(info.wait_semas)>>
        wait_stage_masks;
    wait_stage_masks.fill(vk::PipelineStageFlagBits::eAllCommands);

    const vk::TimelineSemaphoreSubmitInfo timeline_si = {
        .waitSemaphoreValueCount = info.num_wait_semas,
        .pWaitSemaphoreValues = info.wait_ticks.data(),
        .signalSemaphoreValueCount = info.num_signal_semas,
        .pSignalSemaphoreValues = info.signal_ticks.data(),
    };

    const vk::SubmitInfo submit_info = {
        .pNext = &timeline_si,
        .waitSemaphoreCount = info.num_wait_semas,
        .pWaitSemaphores = info.wait_semas.data(),
        .pWaitDstStageMask = wait_stage_masks.data(),
        .commandBufferCount = static_cast<u32>(cmd_buffers.size()),
        .pCommandBuffers = cmd_buffers.data(),
        .signalSemaphoreCount = info.num_signal_semas,
        .pSignalSemaphores = info.signal_semas.data(),
    };

    ImGui::Core::TextureManager::Submit();
    auto submit_result = instance.GetGraphicsQueue().submit(submit_info, info.fence);
    if (submit_result == vk::Result::eErrorDeviceLost) {
        instance.LogDeviceLost("queue submit");
    }
    ASSERT_MSG(submit_result == vk::Result::eSuccess, "Queue submit failed: {}",
               vk::to_string(submit_result));

    work_semaphore.Refresh();
    BeginSession();

    // Apply pending operations
    PopPendingOperations();
}

void Scheduler::PriorityPendingOpsThread(std::stop_token stoken) {
    Common::SetCurrentThreadName("shadPS4:GpuSchedPriorityPendingOpsRunner");

    while (!stoken.stop_requested()) {
        PendingOp op;
        {
            std::unique_lock lk(priority_pending_ops_mutex);
            priority_pending_ops_cv.wait(lk, stoken,
                                         [this] { return !priority_pending_ops.empty(); });
            if (stoken.stop_requested()) {
                break;
            }

            op = std::move(priority_pending_ops.front());
            priority_pending_ops.pop();
        }

        work_semaphore.Wait(op.gpu_tick);
        if (stoken.stop_requested()) {
            break;
        }

        op.callback();
    }
}

namespace {
/// Stands in for a command buffer when only the dirty flags of a commit should change.
struct NullRecorder {
#define NULL_RECORDER_OP(name)                                                                     \
    template <typename... Args>                                                                    \
    void name(Args&&...) const {}
    NULL_RECORDER_OP(setViewportWithCount)
    NULL_RECORDER_OP(setScissorWithCount)
    NULL_RECORDER_OP(setDepthTestEnable)
    NULL_RECORDER_OP(setDepthWriteEnable)
    NULL_RECORDER_OP(setDepthCompareOp)
    NULL_RECORDER_OP(setDepthBoundsTestEnable)
    NULL_RECORDER_OP(setDepthBounds)
    NULL_RECORDER_OP(setDepthBiasEnable)
    NULL_RECORDER_OP(setDepthBias)
    NULL_RECORDER_OP(setStencilTestEnable)
    NULL_RECORDER_OP(setStencilOp)
    NULL_RECORDER_OP(setStencilReference)
    NULL_RECORDER_OP(setStencilWriteMask)
    NULL_RECORDER_OP(setStencilCompareMask)
    NULL_RECORDER_OP(setPrimitiveRestartEnable)
    NULL_RECORDER_OP(setRasterizerDiscardEnable)
    NULL_RECORDER_OP(setCullMode)
    NULL_RECORDER_OP(setFrontFace)
    NULL_RECORDER_OP(setBlendConstants)
    NULL_RECORDER_OP(setColorWriteMaskEXT)
    NULL_RECORDER_OP(setLineWidth)
    NULL_RECORDER_OP(setAttachmentFeedbackLoopEnableEXT)
#undef NULL_RECORDER_OP
};
} // namespace

void DynamicState::Commit(const Instance& instance, const vk::CommandBuffer& cmdbuf) {
    CommitTo(instance, cmdbuf);
}

void DynamicState::MarkCommitted(const Instance& instance) {
    CommitTo(instance, NullRecorder{});
}

template <typename Cmd>
void DynamicState::CommitTo(const Instance& instance, const Cmd& cmdbuf) {
    if (dirty_state.viewports) {
        dirty_state.viewports = false;
        cmdbuf.setViewportWithCount(viewports);
    }
    if (dirty_state.scissors) {
        dirty_state.scissors = false;
        cmdbuf.setScissorWithCount(scissors);
    }
    if (dirty_state.depth_test_enabled) {
        dirty_state.depth_test_enabled = false;
        cmdbuf.setDepthTestEnable(depth_test_enabled);
    }
    if (dirty_state.depth_write_enabled) {
        dirty_state.depth_write_enabled = false;
        // Note that this must be set in a command buffer even if depth test is disabled.
        cmdbuf.setDepthWriteEnable(depth_write_enabled);
    }
    if (depth_test_enabled && dirty_state.depth_compare_op) {
        dirty_state.depth_compare_op = false;
        cmdbuf.setDepthCompareOp(depth_compare_op);
    }
    if (dirty_state.depth_bounds_test_enabled) {
        dirty_state.depth_bounds_test_enabled = false;
        if (instance.IsDepthBoundsSupported()) {
            cmdbuf.setDepthBoundsTestEnable(depth_bounds_test_enabled);
        }
    }
    if (depth_bounds_test_enabled && dirty_state.depth_bounds) {
        dirty_state.depth_bounds = false;
        if (instance.IsDepthBoundsSupported()) {
            cmdbuf.setDepthBounds(depth_bounds_min, depth_bounds_max);
        }
    }
    if (dirty_state.depth_bias_enabled) {
        dirty_state.depth_bias_enabled = false;
        cmdbuf.setDepthBiasEnable(depth_bias_enabled);
    }
    if (depth_bias_enabled && dirty_state.depth_bias) {
        dirty_state.depth_bias = false;
        cmdbuf.setDepthBias(depth_bias_constant, depth_bias_clamp, depth_bias_slope);
    }
    if (dirty_state.stencil_test_enabled) {
        dirty_state.stencil_test_enabled = false;
        cmdbuf.setStencilTestEnable(stencil_test_enabled);
    }
    if (stencil_test_enabled) {
        if (dirty_state.stencil_front_ops && dirty_state.stencil_back_ops &&
            stencil_front_ops == stencil_back_ops) {
            dirty_state.stencil_front_ops = false;
            dirty_state.stencil_back_ops = false;
            cmdbuf.setStencilOp(vk::StencilFaceFlagBits::eFrontAndBack, stencil_front_ops.fail_op,
                                stencil_front_ops.pass_op, stencil_front_ops.depth_fail_op,
                                stencil_front_ops.compare_op);
        } else {
            if (dirty_state.stencil_front_ops) {
                dirty_state.stencil_front_ops = false;
                cmdbuf.setStencilOp(vk::StencilFaceFlagBits::eFront, stencil_front_ops.fail_op,
                                    stencil_front_ops.pass_op, stencil_front_ops.depth_fail_op,
                                    stencil_front_ops.compare_op);
            }
            if (dirty_state.stencil_back_ops) {
                dirty_state.stencil_back_ops = false;
                cmdbuf.setStencilOp(vk::StencilFaceFlagBits::eBack, stencil_back_ops.fail_op,
                                    stencil_back_ops.pass_op, stencil_back_ops.depth_fail_op,
                                    stencil_back_ops.compare_op);
            }
        }
        if (dirty_state.stencil_front_reference && dirty_state.stencil_back_reference &&
            stencil_front_reference == stencil_back_reference) {
            dirty_state.stencil_front_reference = false;
            dirty_state.stencil_back_reference = false;
            cmdbuf.setStencilReference(vk::StencilFaceFlagBits::eFrontAndBack,
                                       stencil_front_reference);
        } else {
            if (dirty_state.stencil_front_reference) {
                dirty_state.stencil_front_reference = false;
                cmdbuf.setStencilReference(vk::StencilFaceFlagBits::eFront,
                                           stencil_front_reference);
            }
            if (dirty_state.stencil_back_reference) {
                dirty_state.stencil_back_reference = false;
                cmdbuf.setStencilReference(vk::StencilFaceFlagBits::eBack, stencil_back_reference);
            }
        }
        if (dirty_state.stencil_front_write_mask && dirty_state.stencil_back_write_mask &&
            stencil_front_write_mask == stencil_back_write_mask) {
            dirty_state.stencil_front_write_mask = false;
            dirty_state.stencil_back_write_mask = false;
            cmdbuf.setStencilWriteMask(vk::StencilFaceFlagBits::eFrontAndBack,
                                       stencil_front_write_mask);
        } else {
            if (dirty_state.stencil_front_write_mask) {
                dirty_state.stencil_front_write_mask = false;
                cmdbuf.setStencilWriteMask(vk::StencilFaceFlagBits::eFront,
                                           stencil_front_write_mask);
            }
            if (dirty_state.stencil_back_write_mask) {
                dirty_state.stencil_back_write_mask = false;
                cmdbuf.setStencilWriteMask(vk::StencilFaceFlagBits::eBack, stencil_back_write_mask);
            }
        }
        if (dirty_state.stencil_front_compare_mask && dirty_state.stencil_back_compare_mask &&
            stencil_front_compare_mask == stencil_back_compare_mask) {
            dirty_state.stencil_front_compare_mask = false;
            dirty_state.stencil_back_compare_mask = false;
            cmdbuf.setStencilCompareMask(vk::StencilFaceFlagBits::eFrontAndBack,
                                         stencil_front_compare_mask);
        } else {
            if (dirty_state.stencil_front_compare_mask) {
                dirty_state.stencil_front_compare_mask = false;
                cmdbuf.setStencilCompareMask(vk::StencilFaceFlagBits::eFront,
                                             stencil_front_compare_mask);
            }
            if (dirty_state.stencil_back_compare_mask) {
                dirty_state.stencil_back_compare_mask = false;
                cmdbuf.setStencilCompareMask(vk::StencilFaceFlagBits::eBack,
                                             stencil_back_compare_mask);
            }
        }
    }
    if (dirty_state.primitive_restart_enable) {
        dirty_state.primitive_restart_enable = false;
        cmdbuf.setPrimitiveRestartEnable(primitive_restart_enable);
    }
    if (dirty_state.rasterizer_discard_enable) {
        dirty_state.rasterizer_discard_enable = false;
        cmdbuf.setRasterizerDiscardEnable(rasterizer_discard_enable);
    }
    if (dirty_state.cull_mode) {
        dirty_state.cull_mode = false;
        cmdbuf.setCullMode(cull_mode);
    }
    if (dirty_state.front_face) {
        dirty_state.front_face = false;
        cmdbuf.setFrontFace(front_face);
    }
    if (dirty_state.blend_constants) {
        dirty_state.blend_constants = false;
        cmdbuf.setBlendConstants(blend_constants.data());
    }
    if (dirty_state.color_write_masks) {
        dirty_state.color_write_masks = false;
        if (instance.IsDynamicColorWriteMaskSupported()) {
            cmdbuf.setColorWriteMaskEXT(0, color_write_masks);
        }
    }
    if (dirty_state.line_width) {
        dirty_state.line_width = false;
        cmdbuf.setLineWidth(line_width);
    }
    if (dirty_state.feedback_loop_enabled && instance.IsAttachmentFeedbackLoopLayoutSupported()) {
        dirty_state.feedback_loop_enabled = false;
        cmdbuf.setAttachmentFeedbackLoopEnableEXT(feedback_loop_enabled);
    }
}

} // namespace Vulkan
