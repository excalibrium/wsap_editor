#ifndef WSAP_UI_APP_H
#define WSAP_UI_APP_H

#include <stdint.h>

/* Computes the next recurring poll deadline in monotonic nanoseconds.
 * YASL advances from the previous deadline until it misses an interval.
 * It then restarts at dispatch. Work in the callback consumes that interval. */
static inline uint64_t wsap_app_next_poll_ns(uint64_t due_ns, uint64_t start_ns, uint64_t wait_ns)
{
    uint64_t next = due_ns + wait_ns;
    return next > start_ns ? next : start_ns + wait_ns;
}

/* Runs the wsap_editor IDE event loop and returns the process exit status. */
int wsap_app_run(int argc, char **argv);

#endif /* WSAP_UI_APP_H */
