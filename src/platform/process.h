#ifndef WSAP_PLATFORM_PROCESS_H
#define WSAP_PLATFORM_PROCESS_H

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <unistd.h>

/* An owned, nonblocking stream to one child or socket. Only its owner can read or write. */
#ifdef _WIN32
typedef struct wsap_win_pipe *wsap_pipe;
#define WSAP_NO_PIPE NULL
#else
typedef int wsap_pipe;
#define WSAP_NO_PIPE (-1)
#endif

/* Sends standard error to the null device, a separate pipe, or standard output. */
enum wsap_stderr_mode { WSAP_DISCARD, WSAP_CAPTURE, WSAP_MERGE };

/* All strings are borrowed during launch. argv is NULL-terminated. env entries
 * override inherited variables. Unused input and output use the null device. */
struct wsap_spawn {
    char *const *argv;
    const char *cwd;
    const char *const *env;
    size_t env_count;
    bool input;
    bool output;
    enum wsap_stderr_mode errors;
    /* Isolate descendants for cancellation. Windows always uses a job. */
    bool process_group;
#ifdef _WIN32
    /* Append a private, inheritable auto-reset event as the last argument. */
    bool interrupt_event;
#endif
};

/* Owns the child's streams and process. A wait retains the exit code or signal
 * until stop releases any remaining streams. */
struct wsap_process {
    wsap_pipe in, out, err;
    int pid, code, signal_number;
#ifdef _WIN32
    void *handle;
    void *job;
    void *interrupt;
#else
    bool process_group;
#endif
};

/* Starts argv directly. On success the caller must call wsap_process_stop. */
bool wsap_process_start(struct wsap_process *child, const struct wsap_spawn *spec);
/* Waits up to timeout_ms for exit. Negative means indefinitely. Reaps once. */
bool wsap_process_wait(struct wsap_process *child, int timeout_ms);
/* Closes pipes, requests termination, and forces exit after grace_ms. */
void wsap_process_stop(struct wsap_process *child, int grace_ms);
/* Interrupts a running interpreter, returning false if the request fails. */
bool wsap_process_interrupt(struct wsap_process *child);
/* Checks whether a previously started process still runs without reaping it. */
bool wsap_process_running(const struct wsap_process *child);

/* Writes the path of the program that process pid runs. Returns false if the process ended or
 * belongs to another user. */
bool wsap_process_program(int pid, char *path, size_t size);
/* Lists the TCP ports on which process pid accepts connections, up to capacity. Returns their
 * number, or zero if the system does not tell. */
size_t wsap_process_ports(int pid, uint16_t *ports, size_t capacity);

/* Connects to a TCP port of this computer, waiting at most one second. On success the
 * caller owns both streams, which share the connection. Closing both ends it. */
bool wsap_connect_loopback(int port, bool ipv6, wsap_pipe *in, wsap_pipe *out);
/* Returns a port of 127.0.0.1 that no program uses at the moment, or 0. */
int wsap_free_loopback_port(void);
/* Confirms the data that was read from a connection. Linux otherwise waits up to 40 ms, and the
 * other side can hold back the rest of its answer for that time. */
void wsap_socket_acknowledge(wsap_pipe stream);

/* Returns a pollable descriptor or native event, or -1 for an absent stream. */
int wsap_pipe_fd(wsap_pipe stream);
/* Returns bytes read, zero at EOF, or -1 with errno, including EAGAIN. */
ssize_t wsap_pipe_read(wsap_pipe stream, void *data, size_t size);
/* Returns bytes accepted, or -1 with errno. After EAGAIN, retry with the same
 * prefix bytes and at least the same length so a pending Windows write can
 * report its completed byte count. */
ssize_t wsap_pipe_write(wsap_pipe stream, const void *data, size_t size);
/* Closes the stream and sets it to WSAP_NO_PIPE. */
void wsap_pipe_close(wsap_pipe *stream);

#endif
