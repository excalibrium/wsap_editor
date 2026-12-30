#ifndef WSAP_TEST_WIN32_CLOCK_H
#define WSAP_TEST_WIN32_CLOCK_H

#include "platform/clock.h"
#include <windows.h>

#define CLOCK_MONOTONIC 1

/* Supplies the monotonic clock used for test deadlines. */
static inline int clock_gettime(int clock, struct timespec *ts)
{
    if (clock != CLOCK_MONOTONIC) return -1;
    uint64_t ns = wsap_clock_ns();
    ts->tv_sec = (time_t)(ns / 1000000000);
    ts->tv_nsec = (long)(ns % 1000000000);
    return 0;
}

/* Waits for the requested test interval, rounded up to milliseconds. */
static inline int nanosleep(const struct timespec *ts, struct timespec *remaining)
{
    (void)remaining;
    Sleep((DWORD)(ts->tv_sec * 1000 + (ts->tv_nsec + 999999) / 1000000));
    return 0;
}

#endif
