#ifndef WSAP_PLATFORM_CLOCK_H
#define WSAP_PLATFORM_CLOCK_H

#include <stdint.h>
#include <time.h>

/* Returns nanoseconds on the system monotonic clock, or zero on failure. */
#ifdef _WIN32
uint64_t wsap_clock_ns(void);
#else
static inline uint64_t wsap_clock_ns(void)
{
    struct timespec ts;
    if (clock_gettime(CLOCK_MONOTONIC, &ts) != 0)
        return 0;
    return (uint64_t)ts.tv_sec * UINT64_C(1000000000) + (uint64_t)ts.tv_nsec;
}
#endif

#endif
