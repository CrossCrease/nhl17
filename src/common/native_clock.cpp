// SPDX-FileCopyrightText: Copyright 2020 yuzu Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include "common/native_clock.h"
#include "common/rdtsc.h"
#include "common/uint128.h"

namespace Common {

u64 HostTscFrequency() {
    static const u64 frequency = EstimateRDTSCFrequency();
    return frequency;
}

u64 GuestTscFactor() {
    static const u64 factor = (GuestTscFrequency << 32) / HostTscFrequency();
    return factor;
}

u64 HostToGuestTsc(u64 host_tsc) {
    const u64 factor = GuestTscFactor();
    const u64 high = MultiplyHigh(host_tsc, factor);
    const u64 low = host_tsc * factor;
    return (high << 32) | (low >> 32);
}

u64 ReadGuestTsc() {
    return HostToGuestTsc(FencedRDTSC());
}

NativeClock::NativeClock()
    : rdtsc_frequency{GuestTscFrequency},
      ns_rdtsc_factor{GetFixedPoint64Factor(std::nano::den, rdtsc_frequency)},
      us_rdtsc_factor{GetFixedPoint64Factor(std::micro::den, rdtsc_frequency)},
      ms_rdtsc_factor{GetFixedPoint64Factor(std::milli::den, rdtsc_frequency)} {
    HostTscFrequency();
}

u64 NativeClock::GetTimeNS(u64 base_ptc /*= 0*/) const {
    return MultiplyHigh(GetUptime() - base_ptc, ns_rdtsc_factor);
}

u64 NativeClock::GetTimeUS(u64 base_ptc /*= 0*/) const {
    return MultiplyHigh(GetUptime() - base_ptc, us_rdtsc_factor);
}

u64 NativeClock::GetTimeMS(u64 base_ptc /*= 0*/) const {
    return MultiplyHigh(GetUptime() - base_ptc, ms_rdtsc_factor);
}

u64 NativeClock::GetUptime() const {
    return ReadGuestTsc();
}

} // namespace Common
