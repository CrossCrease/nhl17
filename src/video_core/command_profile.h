// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include "common/performance_scope.h"
#include "common/types.h"

namespace VideoCore {

struct CommandProfile {
    Common::PerformanceTotal draws, dispatches, shaders, pipelines, recording, waits, submits;
    Common::PerformanceTotal images, staging, tiling, allocation;
    Common::PerformanceTotal lookup, tracking, protection;
    u64 staged_bytes{};

    static CommandProfile& Current() {
        static thread_local CommandProfile profile;
        return profile;
    }
};

} // namespace VideoCore

#define COMMAND_SCOPE(name, field)                                                                 \
    static thread_local Common::PerformanceSample performance_sample;                              \
    const Common::PerformanceScope performance_scope {                                             \
        name, performance_sample, Common::PerformanceScope::Enabled()                              \
                                      ? &VideoCore::CommandProfile::Current().field                \
                                      : nullptr                                                    \
    }
