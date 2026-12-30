#ifndef WSAP_WIN32_POLL_H
#define WSAP_WIN32_POLL_H

/* Manual-reset events use the same ready bit as the YASL Windows loop. */
#define POLLIN 1
#define POLLOUT 2
#define POLLERR 4
#define POLLHUP 8
#define POLLNVAL 16

typedef unsigned nfds_t;
/* fd is the signed 32-bit representation of a Windows event handle. */
struct pollfd { int fd; short events, revents; };

/* Waits for native handles. A negative timeout waits indefinitely. */
int poll(struct pollfd *fds, nfds_t count, int timeout_ms);

#endif
