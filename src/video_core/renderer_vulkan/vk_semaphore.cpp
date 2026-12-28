// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <limits>
#include "video_core/renderer_vulkan/vk_instance.h"
#include "video_core/renderer_vulkan/vk_semaphore.h"

#include "common/assert.h"
#include "common/performance_scope.h"

namespace Vulkan {

constexpr u64 WAIT_TIMEOUT = std::numeric_limits<u64>::max();

Semaphore::Semaphore(const Instance& instance_) : instance{instance_} {
    const vk::StructureChain semaphore_chain = {
        vk::SemaphoreCreateInfo{},
        vk::SemaphoreTypeCreateInfo{
            .semaphoreType = vk::SemaphoreType::eTimeline,
            .initialValue = 0,
        },
    };
    auto [semaphore_result, sem] =
        instance.GetDevice().createSemaphoreUnique(semaphore_chain.get());
    ASSERT_MSG(semaphore_result == vk::Result::eSuccess, "Failed to create master semaphore: {}",
               vk::to_string(semaphore_result));
    semaphore = std::move(sem);
}

Semaphore::~Semaphore() = default;

void Semaphore::Refresh() {
    const auto [result, counter] = instance.GetDevice().getSemaphoreCounterValue(*semaphore);
    if (result == vk::Result::eErrorDeviceLost) {
        instance.LogDeviceLost("reading the GPU timeline");
    }
    ASSERT_MSG(result == vk::Result::eSuccess, "Failed to get master semaphore value: {}",
               vk::to_string(result));
    AdvanceGpuTick(counter);
}

void Semaphore::AdvanceGpuTick(u64 completed) {
    auto known = KnownGpuTick();
    while (known < completed &&
           !gpu_tick.compare_exchange_weak(known, completed, std::memory_order_acq_rel,
                                           std::memory_order_acquire)) {
    }
}

void Semaphore::Wait(u64 tick) {
    PERFORMANCE_SCOPE("SemaphoreWait");
    // No need to wait if the GPU is ahead of the tick
    if (IsFree(tick)) {
        return;
    }
    // Update the GPU tick and try again
    Refresh();
    if (IsFree(tick)) {
        return;
    }

    // If none of the above is hit, fallback to a regular wait
    const vk::SemaphoreWaitInfo wait_info = {
        .semaphoreCount = 1,
        .pSemaphores = &semaphore.get(),
        .pValues = &tick,
    };

    vk::Result result;
    do {
        result = instance.GetDevice().waitSemaphores(&wait_info, WAIT_TIMEOUT);
    } while (result == vk::Result::eTimeout);
    if (result == vk::Result::eErrorDeviceLost) {
        instance.LogDeviceLost("waiting for the GPU timeline");
    }
    ASSERT_MSG(result == vk::Result::eSuccess, "GPU timeline wait failed: {}", vk::to_string(result));
    AdvanceGpuTick(tick);
}

} // namespace Vulkan
