/*
 * ios_compat.h: force-included (-include) when building btsink against the iPhoneOS 9.3 SDK.
 * The SDK has no clock_gettime/CLOCK_MONOTONIC (added in iOS 10). BTstack's POSIX run loop needs them.
 */
#ifndef IOS_COMPAT_H
#define IOS_COMPAT_H

#include <mach/mach_time.h>
#include <stdint.h>
#include <time.h>

#ifndef CLOCK_MONOTONIC
#define CLOCK_MONOTONIC 6
#define CLOCK_REALTIME  0

typedef int clockid_t_compat;

static inline int clock_gettime(clockid_t_compat clk, struct timespec * ts)
{
    (void) clk; // only a monotonic clock is ever asked for
    static mach_timebase_info_data_t tb;
    if (tb.denom == 0) mach_timebase_info(&tb);
    uint64_t ns = mach_absolute_time() * tb.numer / tb.denom;
    ts->tv_sec = (time_t)(ns / 1000000000ull);
    ts->tv_nsec = (long)(ns % 1000000000ull);
    return 0;
}
#endif

#endif
