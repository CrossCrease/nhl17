// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#pragma once

#include <chrono>
#include "common/types.h"

namespace Common {

/// TSC frequency of the PS4 (base model). Games may hardcode it instead of asking the kernel
/// (NHL 15 does), so the guest sees a TSC that ticks at this rate whatever the host's rate is.
constexpr u64 GuestTscFrequency = 1'610'784'134;

/// Host TSC frequency, measured once.
u64 HostTscFrequency();

/// 32.32 fixed-point factor from host TSC ticks to guest TSC ticks.
u64 GuestTscFactor();

/// Converts a host TSC value to the guest TSC: (host * GuestTscFactor()) >> 32.
u64 HostToGuestTsc(u64 host_tsc);

/// Reads the guest TSC (the host TSC scaled to GuestTscFrequency).
u64 ReadGuestTsc();

class NativeClock final {
public:
    explicit NativeClock();

    u64 GetTscFrequency() const {
        return rdtsc_frequency;
    }

    u64 GetTimeNS(u64 base_ptc = 0) const;
    u64 GetTimeUS(u64 base_ptc = 0) const;
    u64 GetTimeMS(u64 base_ptc = 0) const;
    u64 GetUptime() const;

private:
    u64 rdtsc_frequency;
    u64 ns_rdtsc_factor;
    u64 us_rdtsc_factor;
    u64 ms_rdtsc_factor;
};

} // namespace Common
