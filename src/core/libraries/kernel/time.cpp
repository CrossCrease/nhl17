// SPDX-FileCopyrightText: Copyright 2024-2026 shadPS4 Emulator Project
// SPDX-License-Identifier: GPL-2.0-or-later

#include <atomic>
#include <cstdlib>
#include <ctime>
#include <string>
#include <string_view>
#include <thread>

#include <fmt/format.h>

#include "common/assert.h"
#include "common/native_clock.h"
#include "common/thread.h"
#include "core/libraries/kernel/kernel.h"
#include "core/libraries/kernel/orbis_error.h"
#include "core/libraries/kernel/posix_error.h"
#include "core/libraries/kernel/time.h"
#include "core/libraries/libs.h"

#ifdef _WIN64
#include <windows.h>
#include "common/ntapi.h"
#else
#if defined(__APPLE__) || defined(__FreeBSD__)
#include <date/tz.h>
#endif
#include <ctime>
#include <sys/resource.h>
#include <sys/time.h>
#include <unistd.h>
#endif

namespace Libraries::Kernel {

static u64 initial_ptc;
static std::chrono::system_clock::time_point network_boottime;
static std::chrono::steady_clock::time_point initial_uptime;
static std::unique_ptr<Common::NativeClock> clock;

u64 PS4_SYSV_ABI sceKernelGetTscFrequency() {
    return clock->GetTscFrequency();
}

u64 PS4_SYSV_ABI sceKernelGetProcessTime() {
    // TODO: this timer should support suspends, so initial ptc needs to be updated on wake up
    return clock->GetTimeUS(initial_ptc);
}

u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounter() {
    return clock->GetUptime() - initial_ptc;
}

u64 PS4_SYSV_ABI sceKernelGetProcessTimeCounterFrequency() {
    return clock->GetTscFrequency();
}

u64 PS4_SYSV_ABI sceKernelReadTsc() {
    return clock->GetUptime();
}

static s32 posix_nanosleep_impl(const OrbisKernelTimespec* rqtp, OrbisKernelTimespec* rmtp,
                                const bool interruptible) {
    if (!rqtp || rqtp->tv_sec < 0 || rqtp->tv_nsec < 0 || rqtp->tv_nsec >= 1'000'000'000) {
        SetPosixErrno(EINVAL);
        return -1;
    }
    const auto duration = std::chrono::nanoseconds(rqtp->tv_sec * 1'000'000'000 + rqtp->tv_nsec);
    std::chrono::nanoseconds remain;
    const auto uninterrupted = Common::AccurateSleep(duration, &remain, interruptible);
    if (rmtp) {
        rmtp->tv_sec = remain.count() / 1'000'000'000;
        rmtp->tv_nsec = remain.count() % 1'000'000'000;
    }
    if (!uninterrupted) {
        SetPosixErrno(EINTR);
        return -1;
    }
    return 0;
}

s32 PS4_SYSV_ABI posix_nanosleep(const OrbisKernelTimespec* rqtp, OrbisKernelTimespec* rmtp) {
    return posix_nanosleep_impl(rqtp, rmtp, true);
}

s32 PS4_SYSV_ABI sceKernelNanosleep(const OrbisKernelTimespec* rqtp, OrbisKernelTimespec* rmtp) {
    if (const auto ret = posix_nanosleep_impl(rqtp, rmtp, false); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_usleep(u32 microseconds) {
    const OrbisKernelTimespec ts = {
        .tv_sec = microseconds / 1'000'000,
        .tv_nsec = (microseconds % 1'000'000) * 1'000,
    };
    return posix_nanosleep(&ts, nullptr);
}

s32 PS4_SYSV_ABI sceKernelUsleep(u32 microseconds) {
    const OrbisKernelTimespec ts = {
        .tv_sec = microseconds / 1'000'000,
        .tv_nsec = (microseconds % 1'000'000) * 1'000,
    };
    return sceKernelNanosleep(&ts, nullptr);
}

u32 PS4_SYSV_ABI posix_sleep(u32 seconds) {
    const OrbisKernelTimespec ts = {
        .tv_sec = seconds,
        .tv_nsec = 0,
    };
    OrbisKernelTimespec rm;
    if (const auto ret = posix_nanosleep(&ts, &rm); ret < 0) {
        return *__Error() == POSIX_EINTR ? rm.tv_sec + (rm.tv_nsec == 0 ? 0 : 1) : seconds;
    }
    return 0;
}

s32 PS4_SYSV_ABI sceKernelSleep(u32 seconds) {
    return sceKernelUsleep(seconds * 1'000'000);
}

s32 PS4_SYSV_ABI posix_clock_gettime(u32 clock_id, OrbisKernelTimespec* ts) {
    if (ts == nullptr) {
        SetPosixErrno(EFAULT);
        return -1;
    }

    if (clock_id == ORBIS_CLOCK_PROCTIME) {
        const auto us = sceKernelGetProcessTime();
        ts->tv_sec = static_cast<s64>(us / 1'000'000);
        ts->tv_nsec = static_cast<s64>((us % 1'000'000) * 1000);
        return 0;
    }
    if (clock_id == ORBIS_CLOCK_EXT_NETWORK || clock_id == ORBIS_CLOCK_EXT_DEBUG_NETWORK ||
        clock_id == ORBIS_CLOCK_EXT_AD_NETWORK || clock_id == ORBIS_CLOCK_EXT_RAW_NETWORK) {
        const auto current_time =
            network_boottime + (std::chrono::steady_clock::now() - initial_uptime);
        const auto epoch_ns =
            std::chrono::duration_cast<std::chrono::nanoseconds>(current_time.time_since_epoch())
                .count();

        ts->tv_sec = epoch_ns / 1'000'000'000;
        ts->tv_nsec = epoch_ns % 1'000'000'000;
        return 0;
    }

#ifdef _WIN32
    static const auto FileTimeTo100Ns = [](FILETIME& ft) { return *reinterpret_cast<u64*>(&ft); };
    switch (clock_id) {
    case ORBIS_CLOCK_REALTIME:
    case ORBIS_CLOCK_REALTIME_PRECISE: {
        FILETIME ft;
        GetSystemTimePreciseAsFileTime(&ft);
        static constexpr u64 DeltaEpochIn100ns = 116444736000000000ULL;
        const u64 ns = FileTimeTo100Ns(ft) - DeltaEpochIn100ns;
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case ORBIS_CLOCK_SECOND:
    case ORBIS_CLOCK_REALTIME_FAST: {
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        static constexpr u64 DeltaEpochIn100ns = 116444736000000000ULL;
        const u64 ns = FileTimeTo100Ns(ft) - DeltaEpochIn100ns;
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case ORBIS_CLOCK_UPTIME:
    case ORBIS_CLOCK_UPTIME_PRECISE:
    case ORBIS_CLOCK_MONOTONIC:
    case ORBIS_CLOCK_MONOTONIC_PRECISE:
    case ORBIS_CLOCK_UPTIME_FAST:
    case ORBIS_CLOCK_MONOTONIC_FAST: {
        static LARGE_INTEGER pf = [] {
            LARGE_INTEGER res{};
            QueryPerformanceFrequency(&res);
            return res;
        }();

        LARGE_INTEGER pc{};
        if (!QueryPerformanceCounter(&pc)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        ts->tv_sec = pc.QuadPart / pf.QuadPart;
        ts->tv_nsec = ((pc.QuadPart % pf.QuadPart) * 1000'000'000) / pf.QuadPart;
        return 0;
    }
    case ORBIS_CLOCK_THREAD_CPUTIME_ID: {
        FILETIME ct, et, kt, ut;
        if (!GetThreadTimes(GetCurrentThread(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(ut) + FileTimeTo100Ns(kt);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case ORBIS_CLOCK_VIRTUAL: {
        FILETIME ct, et, kt, ut;
        if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(ut);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    case ORBIS_CLOCK_PROF: {
        FILETIME ct, et, kt, ut;
        if (!GetProcessTimes(GetCurrentProcess(), &ct, &et, &kt, &ut)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        const u64 ns = FileTimeTo100Ns(kt);
        ts->tv_sec = ns / 10'000'000;
        ts->tv_nsec = (ns % 10'000'000) * 100;
        return 0;
    }
    default:
        SetPosixErrno(EFAULT);
        return -1;
    }
#else
    clockid_t pclock_id;
    switch (clock_id) {
    case ORBIS_CLOCK_REALTIME:
    case ORBIS_CLOCK_REALTIME_PRECISE:
        pclock_id = CLOCK_REALTIME;
        break;
    case ORBIS_CLOCK_SECOND:
    case ORBIS_CLOCK_REALTIME_FAST:
#ifdef CLOCK_REALTIME_COARSE
        pclock_id = CLOCK_REALTIME_COARSE;
#else
        pclock_id = CLOCK_REALTIME;
#endif
        break;
    case ORBIS_CLOCK_UPTIME:
    case ORBIS_CLOCK_UPTIME_PRECISE:
    case ORBIS_CLOCK_MONOTONIC:
    case ORBIS_CLOCK_MONOTONIC_PRECISE:
        pclock_id = CLOCK_MONOTONIC;
        break;
    case ORBIS_CLOCK_UPTIME_FAST:
    case ORBIS_CLOCK_MONOTONIC_FAST:
#ifdef CLOCK_MONOTONIC_COARSE
        pclock_id = CLOCK_MONOTONIC_COARSE;
#else
        pclock_id = CLOCK_MONOTONIC;
#endif
        break;
    case ORBIS_CLOCK_THREAD_CPUTIME_ID:
        pclock_id = CLOCK_THREAD_CPUTIME_ID;
        break;
    case ORBIS_CLOCK_VIRTUAL: {
        rusage ru;
        const auto res = getrusage(RUSAGE_SELF, &ru);
        if (res < 0) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        ts->tv_sec = ru.ru_utime.tv_sec;
        ts->tv_nsec = ru.ru_utime.tv_usec * 1000;
        return 0;
    }
    case ORBIS_CLOCK_PROF: {
        rusage ru;
        const auto res = getrusage(RUSAGE_SELF, &ru);
        if (res < 0) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        ts->tv_sec = ru.ru_stime.tv_sec;
        ts->tv_nsec = ru.ru_stime.tv_usec * 1000;
        return 0;
    }
    default:
        SetPosixErrno(EFAULT);
        return -1;
    }

    timespec t{};
    const auto result = clock_gettime(pclock_id, &t);
    ts->tv_sec = t.tv_sec;
    ts->tv_nsec = t.tv_nsec;
    if (result < 0) {
        SetPosixErrno(errno);
        return -1;
    }
    return 0;
#endif
}

s32 PS4_SYSV_ABI sceKernelClockGettime(const u32 clock_id, OrbisKernelTimespec* ts) {
    if (const auto ret = posix_clock_gettime(clock_id, ts); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_clock_getres(u32 clock_id, OrbisKernelTimespec* res) {
    if (res == nullptr) {
        SetPosixErrno(EFAULT);
        return -1;
    }

    if (clock_id == ORBIS_CLOCK_EXT_NETWORK || clock_id == ORBIS_CLOCK_EXT_DEBUG_NETWORK ||
        clock_id == ORBIS_CLOCK_EXT_AD_NETWORK || clock_id == ORBIS_CLOCK_EXT_RAW_NETWORK) {
        res->tv_sec = 0;
        res->tv_nsec = 1;
        return 0;
    }

#ifdef _WIN32
    switch (clock_id) {
    case ORBIS_CLOCK_SECOND:
    case ORBIS_CLOCK_REALTIME_FAST: {
        DWORD timeAdjustment;
        DWORD timeIncrement;
        BOOL isTimeAdjustmentDisabled;
        if (!GetSystemTimeAdjustment(&timeAdjustment, &timeIncrement, &isTimeAdjustmentDisabled)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        res->tv_sec = 0;
        res->tv_nsec = timeIncrement * 100;
        return 0;
    }
    case ORBIS_CLOCK_REALTIME:
    case ORBIS_CLOCK_REALTIME_PRECISE:
    case ORBIS_CLOCK_UPTIME:
    case ORBIS_CLOCK_UPTIME_PRECISE:
    case ORBIS_CLOCK_MONOTONIC:
    case ORBIS_CLOCK_MONOTONIC_PRECISE:
    case ORBIS_CLOCK_UPTIME_FAST:
    case ORBIS_CLOCK_MONOTONIC_FAST: {
        LARGE_INTEGER pf;
        if (!QueryPerformanceFrequency(&pf)) {
            SetPosixErrno(EFAULT);
            return -1;
        }
        res->tv_sec = 0;
        res->tv_nsec =
            std::max(static_cast<s32>((1000000000 + (pf.QuadPart >> 1)) / pf.QuadPart), 1);
        return 0;
    }
    default:
        UNREACHABLE();
    }
#else
    clockid_t pclock_id;
    switch (clock_id) {
    case ORBIS_CLOCK_REALTIME:
    case ORBIS_CLOCK_REALTIME_PRECISE:
        pclock_id = CLOCK_REALTIME;
        break;
    case ORBIS_CLOCK_SECOND:
    case ORBIS_CLOCK_REALTIME_FAST:
#ifdef CLOCK_REALTIME_COARSE
        pclock_id = CLOCK_REALTIME_COARSE;
#else
        pclock_id = CLOCK_REALTIME;
#endif
        break;
    case ORBIS_CLOCK_UPTIME:
    case ORBIS_CLOCK_UPTIME_PRECISE:
    case ORBIS_CLOCK_MONOTONIC:
    case ORBIS_CLOCK_MONOTONIC_PRECISE:
        pclock_id = CLOCK_MONOTONIC;
        break;
    case ORBIS_CLOCK_UPTIME_FAST:
    case ORBIS_CLOCK_MONOTONIC_FAST:
#ifdef CLOCK_MONOTONIC_COARSE
        pclock_id = CLOCK_MONOTONIC_COARSE;
#else
        pclock_id = CLOCK_MONOTONIC;
#endif
        break;
    default:
        UNREACHABLE();
    }

    timespec t{};
    const auto result = clock_getres(pclock_id, &t);
    res->tv_sec = t.tv_sec;
    res->tv_nsec = t.tv_nsec;
    if (result < 0) {
        SetPosixErrno(errno);
        return -1;
    }
    return 0;
#endif
}

s32 PS4_SYSV_ABI sceKernelClockGetres(const u32 clock_id, OrbisKernelTimespec* res) {
    if (const auto ret = posix_clock_getres(clock_id, res); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_gettimeofday(OrbisKernelTimeval* tp, OrbisKernelTimezone* tz) {
#ifdef _WIN64
    if (tp) {
        FILETIME filetime;
        GetSystemTimePreciseAsFileTime(&filetime);

        constexpr u64 UNIX_TIME_START = 0x295E9648864000;
        constexpr u64 TICKS_PER_SECOND = 1000000;

        u64 ticks = filetime.dwHighDateTime;
        ticks <<= 32;
        ticks |= filetime.dwLowDateTime;
        ticks /= 10;
        ticks -= UNIX_TIME_START;

        tp->tv_sec = ticks / TICKS_PER_SECOND;
        tp->tv_usec = ticks % TICKS_PER_SECOND;
    }
    if (tz) {
        static int tzflag = 0;
        if (!tzflag) {
            _tzset();
            tzflag++;
        }
        time_t t = 0;
        time(&t);
        struct tm tm_val;
        localtime_s(&tm_val, &t);
        tz->tz_minuteswest = -static_cast<s32>(_timezone / 60);
        tz->tz_dsttime = (tm_val.tm_isdst > 0) ? 60 : 0;
    }
    return 0;
#else
    timeval tv;
    const auto ret = gettimeofday(&tv, nullptr);
    if (tp) {
        tp->tv_sec = tv.tv_sec;
        tp->tv_usec = tv.tv_usec;
    }
    if (tz) {
        time_t t = tv.tv_sec;
        struct tm tm_val;
        localtime_r(&t, &tm_val);
        s32 is_dst = (tm_val.tm_isdst > 0) ? 1 : 0;
        s32 dst_sec_val = is_dst ? 3600 : 0;
        s32 standard_offset_sec = static_cast<s32>(tm_val.tm_gmtoff) - dst_sec_val;
        tz->tz_minuteswest = standard_offset_sec / 60;
        tz->tz_dsttime = dst_sec_val / 60;
    }
    if (ret < 0) {
        SetPosixErrno(errno);
        return -1;
    }
    return 0;
#endif
}

s32 PS4_SYSV_ABI sceKernelGettimeofday(OrbisKernelTimeval* tp) {
    if (const auto ret = posix_gettimeofday(tp, nullptr); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelGettimezone(OrbisKernelTimezone* tz) {
    if (const auto ret = posix_gettimeofday(nullptr, tz); ret < 0) {
        return ErrnoToSceKernelError(*__Error());
    }
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelConvertLocaltimeToUtc(time_t param_1, int64_t param_2, time_t* seconds,
                                                OrbisKernelTimezone* timezone, s32* dst_seconds) {
    if (timezone) {
        sceKernelGettimezone(timezone);
        param_1 -= (timezone->tz_minuteswest + timezone->tz_dsttime) * 60;
        if (seconds) {
            *seconds = param_1;
        }
        if (dst_seconds) {
            *dst_seconds = timezone->tz_dsttime * 60;
        }
    } else {
        return ORBIS_KERNEL_ERROR_EINVAL;
    }
    return ORBIS_OK;
}

namespace Dev {
u64& GetInitialPtc() {
    return initial_ptc;
}

Common::NativeClock* GetClock() {
    return clock.get();
}

} // namespace Dev

s32 PS4_SYSV_ABI sceKernelConvertUtcToLocaltime(time_t time, time_t* local_time,
                                                struct OrbisTimesec* st, u64* dst_sec) {
    LOG_TRACE(Kernel, "Called");
#ifdef _WIN32
    time_t t = time;
    struct tm tm_val;
    localtime_s(&tm_val, &t);
    s32 is_dst = (tm_val.tm_isdst > 0) ? 1 : 0;
    s32 dst_sec_val = is_dst ? 3600 : 0;
    _tzset();
    s32 west_sec_val = -static_cast<s32>(_timezone);

    if (local_time != nullptr) {
        *local_time = time + west_sec_val + dst_sec_val;
    }

    if (st != nullptr) {
        st->t = time;
        st->west_sec = west_sec_val;
        st->dst_sec = dst_sec_val;
    }

    if (dst_sec != nullptr) {
        *dst_sec = dst_sec_val;
    }
#else
    time_t t = time;
    struct tm tm_val;
    localtime_r(&t, &tm_val);
    s32 is_dst = (tm_val.tm_isdst > 0) ? 1 : 0;
    s32 dst_sec_val = is_dst ? 3600 : 0;
    s32 west_sec_val = static_cast<s32>(tm_val.tm_gmtoff) - dst_sec_val;

    if (local_time != nullptr) {
        *local_time = time + tm_val.tm_gmtoff;
    }

    if (st != nullptr) {
        st->t = time;
        st->west_sec = west_sec_val;
        st->dst_sec = dst_sec_val;
    }

    if (dst_sec != nullptr) {
        *dst_sec = dst_sec_val;
    }
#endif // _WIN32

    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_clock_settime(s32 clock_id, OrbisKernelTimespec* tp) {
    LOG_ERROR(Lib_Kernel, "(STUBBED) called, clock_id: {}", clock_id);
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI posix_settimeofday(OrbisKernelTimeval* _tv, OrbisKernelTimezone* _tz) {
    LOG_ERROR(Lib_Kernel, "(STUBBED) called");
    return ORBIS_OK;
}

s32 PS4_SYSV_ABI sceKernelSettimeofday(OrbisKernelTimeval* _tv, OrbisKernelTimezone* _tz) {
    s32 ret = posix_settimeofday(_tv, _tz);
    if (ret < 0) {
        return ErrnoToSceKernelError(ret);
    }
    return ret;
}


// Developer probe: SHADPS4_LOG_TIME_CALLS=1 logs once per second how often the game called each
// time function, from where, and how far each clock advanced. Off by default.
namespace TimeProbe {
enum Source : int { ReadTsc, TscFreq, ProcTime, ClockGettime, Gettimeofday, Usleep, Nanosleep, Count };
static const char* const kNames[Count] = {"ReadTsc",      "GetTscFrequency", "GetProcessTime",
                                          "clock_gettime", "gettimeofday",    "usleep",
                                          "nanosleep"};
struct Slot {
    std::atomic<u64> calls{0};
    std::atomic<u64> caller{0};
    std::atomic<u64> value{0};  // latest value in ns (sleeps: total requested ns)
};
static Slot slots[Count];
static std::atomic<u64> clock_ids{0}; // bit per clock id seen
static std::atomic<u64> slept_actual_ns[Count]{};
static std::atomic<u64> short_sleeps[Count]{};
static std::atomic<s64> next_report_ns{0};
static u64 last_value[Count]{};

// SHADPS4_DEBUG_TIME_SCALE=<factor> (with the probe on) slows or speeds the clocks the game
// reads through the library (TSC, clock_gettime, gettimeofday) to find which one paces it.
static const double time_scale = [] {
    const char* env = std::getenv("SHADPS4_DEBUG_TIME_SCALE");
    return env ? std::strtod(env, nullptr) : 1.0;
}();
static u64 Scale(u64 value, std::atomic<u64>& origin) {
    if (time_scale == 1.0) {
        return value;
    }
    u64 expected = 0;
    origin.compare_exchange_strong(expected, value);
    const u64 base = origin.load();
    return base + static_cast<u64>(static_cast<double>(value - base) * time_scale);
}
static std::atomic<u64> tsc_origin{0}, clock_origin{0}, tod_origin{0};
// SHADPS4_DEBUG_TIME_SCALE_ONLY=tsc|clock|tod limits the scaling to one clock.
static bool Scaled(const char* source) {
    static const char* only = std::getenv("SHADPS4_DEBUG_TIME_SCALE_ONLY");
    return time_scale != 1.0 && (!only || std::string_view{only} == source);
}

static void Report() {
    const s64 now = std::chrono::duration_cast<std::chrono::nanoseconds>(
                        std::chrono::steady_clock::now().time_since_epoch())
                        .count();
    s64 due = next_report_ns.load(std::memory_order_relaxed);
    if (now < due || !next_report_ns.compare_exchange_strong(due, now + 1'000'000'000)) {
        return;
    }
    std::string line;
    for (int i = 0; i < Count; ++i) {
        const u64 calls = slots[i].calls.exchange(0);
        if (calls == 0) {
            continue;
        }
        const u64 value = slots[i].value.load();
        const double advanced_ms = (i == Usleep || i == Nanosleep)
                                       ? static_cast<double>(value) / 1e6
                                       : static_cast<double>(value - last_value[i]) / 1e6;
        if (i == Usleep || i == Nanosleep) {
            slots[i].value.store(0);
        }
        last_value[i] = value;
        line += fmt::format(" {}:{}x@{:#x}/{:.1f}ms", kNames[i], calls, slots[i].caller.load(),
                            advanced_ms);
        if (i == Usleep || i == Nanosleep) {
            line += fmt::format("(slept {:.1f}ms, {} short)",
                                static_cast<double>(slept_actual_ns[i].exchange(0)) / 1e6,
                                short_sleeps[i].exchange(0));
        }
    }
    LOG_INFO(Kernel, "Time calls:{} clock_ids={:#x}", line, clock_ids.load());
}
static void Hit(Source s, u64 caller, u64 value_ns, bool add = false) {
    slots[s].calls.fetch_add(1, std::memory_order_relaxed);
    slots[s].caller.store(caller, std::memory_order_relaxed);
    if (add) {
        slots[s].value.fetch_add(value_ns, std::memory_order_relaxed);
    } else {
        slots[s].value.store(value_ns, std::memory_order_relaxed);
    }
    Report();
}
static void Slept(Source s, u64 requested_ns, std::chrono::steady_clock::time_point start) {
    const u64 actual = std::chrono::duration_cast<std::chrono::nanoseconds>(
                           std::chrono::steady_clock::now() - start)
                           .count();
    slept_actual_ns[s].fetch_add(actual, std::memory_order_relaxed);
    if (actual + 200'000 < requested_ns) {
        short_sleeps[s].fetch_add(1, std::memory_order_relaxed);
    }
}
#define TP_CALLER reinterpret_cast<u64>(__builtin_return_address(0))

static u64 PS4_SYSV_ABI ReadTscProbe() {
    const u64 v = Scaled("tsc") ? Scale(sceKernelReadTsc(), tsc_origin) : sceKernelReadTsc();
    Hit(ReadTsc, TP_CALLER, clock->GetTimeNS(0));
    return v;
}
static u64 PS4_SYSV_ABI TscFreqProbe() {
    const u64 v = sceKernelGetTscFrequency();
    Hit(TscFreq, TP_CALLER, v);
    return v;
}
static u64 PS4_SYSV_ABI ProcTimeProbe() {
    const u64 v = sceKernelGetProcessTime();
    Hit(ProcTime, TP_CALLER, v * 1000);
    return v;
}
static s32 PS4_SYSV_ABI PosixClockGettimeProbe(u32 id, OrbisKernelTimespec* ts) {
    s32 r = posix_clock_gettime(id, ts);
    if (r == 0 && ts && Scaled("clock")) {
        const u64 ns = Scale(ts->tv_sec * 1'000'000'000ULL + ts->tv_nsec, clock_origin);
        ts->tv_sec = ns / 1'000'000'000ULL;
        ts->tv_nsec = ns % 1'000'000'000ULL;
    }
    if (id < 64) {
        clock_ids.fetch_or(1ULL << id);
    }
    if (r == 0 && ts) {
        Hit(ClockGettime, TP_CALLER, ts->tv_sec * 1'000'000'000ULL + ts->tv_nsec);
    }
    return r;
}
static s32 PS4_SYSV_ABI SceClockGettimeProbe(u32 id, OrbisKernelTimespec* ts) {
    s32 r = sceKernelClockGettime(id, ts);
    if (r == 0 && ts && Scaled("clock")) {
        const u64 ns = Scale(ts->tv_sec * 1'000'000'000ULL + ts->tv_nsec, clock_origin);
        ts->tv_sec = ns / 1'000'000'000ULL;
        ts->tv_nsec = ns % 1'000'000'000ULL;
    }
    if (id < 64) {
        clock_ids.fetch_or(1ULL << id);
    }
    if (r == 0 && ts) {
        Hit(ClockGettime, TP_CALLER, ts->tv_sec * 1'000'000'000ULL + ts->tv_nsec);
    }
    return r;
}
static s32 PS4_SYSV_ABI PosixGettimeofdayProbe(OrbisKernelTimeval* tp, OrbisKernelTimezone* tz) {
    s32 r = posix_gettimeofday(tp, tz);
    if (r == 0 && tp && Scaled("tod")) {
        const u64 us = Scale(tp->tv_sec * 1'000'000ULL + tp->tv_usec, tod_origin);
        tp->tv_sec = us / 1'000'000ULL;
        tp->tv_usec = us % 1'000'000ULL;
    }
    if (tp) {
        Hit(Gettimeofday, TP_CALLER, tp->tv_sec * 1'000'000'000ULL + tp->tv_usec * 1000);
    }
    return r;
}
static s32 PS4_SYSV_ABI SceGettimeofdayProbe(OrbisKernelTimeval* tp) {
    s32 r = sceKernelGettimeofday(tp);
    if (r == 0 && tp && Scaled("tod")) {
        const u64 us = Scale(tp->tv_sec * 1'000'000ULL + tp->tv_usec, tod_origin);
        tp->tv_sec = us / 1'000'000ULL;
        tp->tv_usec = us % 1'000'000ULL;
    }
    if (tp) {
        Hit(Gettimeofday, TP_CALLER, tp->tv_sec * 1'000'000'000ULL + tp->tv_usec * 1000);
    }
    return r;
}
static s32 PS4_SYSV_ABI PosixUsleepProbe(u32 us) {
    Hit(Usleep, TP_CALLER, u64{us} * 1000, true);
    const auto start = std::chrono::steady_clock::now();
    const s32 r = posix_usleep(us);
    Slept(Usleep, u64{us} * 1000, start);
    return r;
}
static s32 PS4_SYSV_ABI SceUsleepProbe(u32 us) {
    Hit(Usleep, TP_CALLER, u64{us} * 1000, true);
    const auto start = std::chrono::steady_clock::now();
    const s32 r = sceKernelUsleep(us);
    Slept(Usleep, u64{us} * 1000, start);
    return r;
}
static s32 PS4_SYSV_ABI PosixNanosleepProbe(const OrbisKernelTimespec* rq, OrbisKernelTimespec* rm) {
    if (rq) {
        Hit(Nanosleep, TP_CALLER, rq->tv_sec * 1'000'000'000ULL + rq->tv_nsec, true);
    }
    const auto start = std::chrono::steady_clock::now();
    const s32 r = posix_nanosleep(rq, rm);
    if (rq) {
        Slept(Nanosleep, rq->tv_sec * 1'000'000'000ULL + rq->tv_nsec, start);
    }
    return r;
}
static s32 PS4_SYSV_ABI SceNanosleepProbe(const OrbisKernelTimespec* rq, OrbisKernelTimespec* rm) {
    if (rq) {
        Hit(Nanosleep, TP_CALLER, rq->tv_sec * 1'000'000'000ULL + rq->tv_nsec, true);
    }
    const auto start = std::chrono::steady_clock::now();
    const s32 r = sceKernelNanosleep(rq, rm);
    if (rq) {
        Slept(Nanosleep, rq->tv_sec * 1'000'000'000ULL + rq->tv_nsec, start);
    }
    return r;
}
} // namespace TimeProbe

void RegisterTime(Core::Loader::SymbolsResolver* sym) {
    clock = std::make_unique<Common::NativeClock>();
    initial_ptc = clock->GetUptime();
    network_boottime = std::chrono::system_clock::now();
    initial_uptime = std::chrono::steady_clock::now();

    // Registered first: the resolver uses the first entry for a NID.
    if (const char* env = std::getenv("SHADPS4_LOG_TIME_CALLS"); env && env[0] == '1') {
        using namespace TimeProbe;
        LIB_FUNCTION("-2IRUCO--PM", "libkernel", 1, "libkernel", ReadTscProbe);
        LIB_FUNCTION("1j3S3n-tTW4", "libkernel", 1, "libkernel", TscFreqProbe);
        LIB_FUNCTION("4J2sUJmuHZQ", "libkernel", 1, "libkernel", ProcTimeProbe);
        LIB_FUNCTION("lLMT9vJAck0", "libkernel", 1, "libkernel", PosixClockGettimeProbe);
        LIB_FUNCTION("lLMT9vJAck0", "libScePosix", 1, "libkernel", PosixClockGettimeProbe);
        LIB_FUNCTION("QBi7HCK03hw", "libkernel", 1, "libkernel", SceClockGettimeProbe);
        LIB_FUNCTION("n88vx3C5nW8", "libkernel", 1, "libkernel", PosixGettimeofdayProbe);
        LIB_FUNCTION("n88vx3C5nW8", "libScePosix", 1, "libkernel", PosixGettimeofdayProbe);
        LIB_FUNCTION("ejekcaNQNq0", "libkernel", 1, "libkernel", SceGettimeofdayProbe);
        LIB_FUNCTION("QcteRwbsnV0", "libkernel", 1, "libkernel", PosixUsleepProbe);
        LIB_FUNCTION("QcteRwbsnV0", "libScePosix", 1, "libkernel", PosixUsleepProbe);
        LIB_FUNCTION("1jfXLRVzisc", "libkernel", 1, "libkernel", SceUsleepProbe);
        LIB_FUNCTION("NhpspxdjEKU", "libkernel", 1, "libkernel", PosixNanosleepProbe);
        LIB_FUNCTION("NhpspxdjEKU", "libScePosix", 1, "libkernel", PosixNanosleepProbe);
        LIB_FUNCTION("yS8U2TGCe1A", "libkernel", 1, "libkernel", PosixNanosleepProbe);
        LIB_FUNCTION("yS8U2TGCe1A", "libScePosix", 1, "libkernel", PosixNanosleepProbe);
        LIB_FUNCTION("QvsZxomvUHs", "libkernel", 1, "libkernel", SceNanosleepProbe);
        LIB_FUNCTION("1jfXLRVzisc", "libkernel", 1, "libkernel", SceUsleepProbe);
    }

    // POSIX
    LIB_FUNCTION("NhpspxdjEKU", "libkernel", 1, "libkernel", posix_nanosleep);
    LIB_FUNCTION("NhpspxdjEKU", "libScePosix", 1, "libkernel", posix_nanosleep);
    LIB_FUNCTION("yS8U2TGCe1A", "libkernel", 1, "libkernel", posix_nanosleep);
    LIB_FUNCTION("yS8U2TGCe1A", "libScePosix", 1, "libkernel", posix_nanosleep);
    LIB_FUNCTION("QcteRwbsnV0", "libkernel", 1, "libkernel", posix_usleep);
    LIB_FUNCTION("QcteRwbsnV0", "libScePosix", 1, "libkernel", posix_usleep);
    LIB_FUNCTION("0wu33hunNdE", "libkernel", 1, "libkernel", posix_sleep);
    LIB_FUNCTION("0wu33hunNdE", "libScePosix", 1, "libkernel", posix_sleep);
    LIB_FUNCTION("lLMT9vJAck0", "libkernel", 1, "libkernel", posix_clock_gettime);
    LIB_FUNCTION("lLMT9vJAck0", "libScePosix", 1, "libkernel", posix_clock_gettime);
    LIB_FUNCTION("smIj7eqzZE8", "libkernel", 1, "libkernel", posix_clock_getres);
    LIB_FUNCTION("smIj7eqzZE8", "libScePosix", 1, "libkernel", posix_clock_getres);
    LIB_FUNCTION("n88vx3C5nW8", "libkernel", 1, "libkernel", posix_gettimeofday);
    LIB_FUNCTION("n88vx3C5nW8", "libScePosix", 1, "libkernel", posix_gettimeofday);
    LIB_FUNCTION("ChCOChPU-YM", "libkernel", 1, "libkernel", sceKernelSettimeofday);
    LIB_FUNCTION("VdXIDAbJ3tQ", "libScePosix", 1, "libkernel", posix_settimeofday);
    LIB_FUNCTION("d7nUj1LOdDU", "libScePosix", 1, "libkernel", posix_clock_settime);

    // Orbis
    LIB_FUNCTION("4J2sUJmuHZQ", "libkernel", 1, "libkernel", sceKernelGetProcessTime);
    LIB_FUNCTION("fgxnMeTNUtY", "libkernel", 1, "libkernel", sceKernelGetProcessTimeCounter);
    LIB_FUNCTION("BNowx2l588E", "libkernel", 1, "libkernel",
                 sceKernelGetProcessTimeCounterFrequency);
    LIB_FUNCTION("-2IRUCO--PM", "libkernel", 1, "libkernel", sceKernelReadTsc);
    LIB_FUNCTION("1j3S3n-tTW4", "libkernel", 1, "libkernel", sceKernelGetTscFrequency);
    LIB_FUNCTION("QvsZxomvUHs", "libkernel", 1, "libkernel", sceKernelNanosleep);
    LIB_FUNCTION("1jfXLRVzisc", "libkernel", 1, "libkernel", sceKernelUsleep);
    LIB_FUNCTION("-ZR+hG7aDHw", "libkernel", 1, "libkernel", sceKernelSleep);
    LIB_FUNCTION("QBi7HCK03hw", "libkernel", 1, "libkernel", sceKernelClockGettime);
    LIB_FUNCTION("wRYVA5Zolso", "libkernel", 1, "libkernel", sceKernelClockGetres);
    LIB_FUNCTION("ejekcaNQNq0", "libkernel", 1, "libkernel", sceKernelGettimeofday);
    LIB_FUNCTION("kOcnerypnQA", "libkernel", 1, "libkernel", sceKernelGettimezone);
    LIB_FUNCTION("0NTHN1NKONI", "libkernel", 1, "libkernel", sceKernelConvertLocaltimeToUtc);
    LIB_FUNCTION("-o5uEDpN+oY", "libkernel", 1, "libkernel", sceKernelConvertUtcToLocaltime);

}

} // namespace Libraries::Kernel
