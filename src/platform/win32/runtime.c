#include "platform/clock.h"
#include "platform/win32/runtime.h"

#include <pthread.h>
#include <process.h>
#include <psapi.h>
#include <stdlib.h>

struct worker {
    void *(*fn)(void *);
    void *arg;
};

static unsigned __stdcall run_worker(void *data)
{
    struct worker start = *(struct worker *)data;
    free(data);
    start.fn(start.arg);
    return 0;
}

int pthread_create(pthread_t *thread, const void *attr, void *(*fn)(void *), void *arg)
{
    if (attr || !thread || !fn) return EINVAL;
    struct worker *start = malloc(sizeof(*start));
    if (!start) return ENOMEM;
    *start = (struct worker){fn, arg};
    uintptr_t handle = _beginthreadex(NULL, 0, run_worker, start, 0, NULL);
    if (!handle) {
        free(start);
        return EAGAIN;
    }
    *thread = (HANDLE)handle;
    return 0;
}

uint64_t wsap_clock_ns(void)
{
    LARGE_INTEGER count, frequency;
    if (!QueryPerformanceFrequency(&frequency) || !QueryPerformanceCounter(&count)) return 0;
    uint64_t ticks = (uint64_t)count.QuadPart;
    uint64_t hz = (uint64_t)frequency.QuadPart;
    return ticks / hz * UINT64_C(1000000000) + ticks % hz * UINT64_C(1000000000) / hz;
}

float wsap_working_set_mib(void)
{
    PROCESS_MEMORY_COUNTERS info;
    if (!GetProcessMemoryInfo(GetCurrentProcess(), &info, sizeof(info))) return 0.0f;
    return (float)((double)info.WorkingSetSize / (1024.0 * 1024.0));
}
