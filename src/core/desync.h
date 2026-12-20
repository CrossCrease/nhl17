// SPDX-License-Identifier: GPL-2.0-or-later
#pragma once

#include <atomic>
#include <cstddef>
#include "common/types.h"

#if defined(_WIN32)
namespace Core {
void SetHeadingCapture(bool enabled);
}
namespace CrossCrease::Desync {
void RecordHeading(const void* context, u32 site);
}
#endif

namespace CrossCrease::Desync {
inline std::atomic<bool> armed{false};
inline std::atomic<u64> base{0};
inline std::atomic<u64> clock_key{0};
inline std::atomic<u32> random_calls{0};
inline std::atomic<u64> last_math{0};
void RecordDrop(const void* context, u32 site, bool root, u32 control, const u32* in, const u32* out);
void Frame();
void Datagram(char direction, const void* data, size_t size);
} // namespace CrossCrease::Desync
