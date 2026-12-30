#ifndef WSAP_WIN32_PTHREAD_H
#define WSAP_WIN32_PTHREAD_H

/* The editor uses joinable workers with no return value, normal mutexes,
 * condition variables, and once-only initialization. */
#include <windows.h>
#include <errno.h>

/* Owns a worker handle until join or detach. */
typedef HANDLE pthread_t;
/* An exclusive, nonrecursive lock. */
typedef SRWLOCK pthread_mutex_t;
/* Waiters share the associated mutex. */
typedef CONDITION_VARIABLE pthread_cond_t;
/* Initialize static guards with PTHREAD_ONCE_INIT. */
typedef INIT_ONCE pthread_once_t;
#define PTHREAD_ONCE_INIT INIT_ONCE_STATIC_INIT

/* Starts a worker with default attributes. The argument belongs to the caller. */
int pthread_create(pthread_t *thread, const void *attr, void *(*fn)(void *), void *arg);

/* Waits for a worker and releases its handle. Workers return no result. */
static inline int pthread_join(pthread_t thread, void **result)
{
    if (result || WaitForSingleObject(thread, INFINITE) != WAIT_OBJECT_0) return EINVAL;
    CloseHandle(thread);
    return 0;
}

/* Releases the handle without waiting for the worker. */
static inline int pthread_detach(pthread_t thread)
{
    return CloseHandle(thread) ? 0 : EINVAL;
}

/* Runs fn synchronously once for each guard. */
static inline void pthread_once(pthread_once_t *guard, void (*fn)(void))
{
    BOOL pending;
    if (InitOnceBeginInitialize(guard, 0, &pending, NULL) && pending) {
        fn();
        InitOnceComplete(guard, 0, NULL);
    }
}

/* Initializes a normal mutex with the default attributes. */
static inline int pthread_mutex_init(pthread_mutex_t *lock, const void *attr)
{
    if (attr) return EINVAL;
    InitializeSRWLock(lock);
    return 0;
}

/* Acquires exclusive ownership of the lock. */
static inline void pthread_mutex_lock(pthread_mutex_t *lock) { AcquireSRWLockExclusive(lock); }
/* Releases a lock held by the calling thread. */
static inline void pthread_mutex_unlock(pthread_mutex_t *lock) { ReleaseSRWLockExclusive(lock); }
/* SRW locks require no cleanup after the last release. */
static inline void pthread_mutex_destroy(pthread_mutex_t *lock) { (void)lock; }

/* Initializes a condition variable with the default attributes. */
static inline int pthread_cond_init(pthread_cond_t *cond, const void *attr)
{
    if (attr) return EINVAL;
    InitializeConditionVariable(cond);
    return 0;
}

/* Releases the mutex while waiting and reacquires it before returning. */
static inline void pthread_cond_wait(pthread_cond_t *cond, pthread_mutex_t *lock)
{
    SleepConditionVariableSRW(cond, lock, INFINITE, 0);
}

/* Wakes one waiter, if present. */
static inline void pthread_cond_signal(pthread_cond_t *cond) { WakeConditionVariable(cond); }
/* Native condition variables require no cleanup after the last wait. */
static inline void pthread_cond_destroy(pthread_cond_t *cond) { (void)cond; }

#endif
