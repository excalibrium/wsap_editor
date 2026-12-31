/* The compatibility header poll.h and winsock2.h both declare struct pollfd, so the
 * streams in pipe.c use sockets only through these functions. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include "platform/win32/child.h"

HANDLE wsap_win_socket_open(int port, bool ipv6)
{
    static bool started;
    WSADATA data;
    if (port <= 0 || port > UINT16_MAX || (!started && WSAStartup(MAKEWORD(2, 2), &data))) return NULL;
    started = true;

    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((u_short)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((u_short)port),
                              .sin6_addr = IN6ADDR_LOOPBACK_INIT};
    SOCKET s = WSASocketW(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return NULL;
    /* Windows retries a refused connection for seconds, so a blocking connect could stall. */
    u_long nonblocking = 1;
    bool ok = !ioctlsocket(s, FIONBIO, &nonblocking);
    if (ok && connect(s, ipv6 ? (struct sockaddr *)&v6 : (struct sockaddr *)&v4,
                      ipv6 ? sizeof(v6) : sizeof(v4))) {
        fd_set writable, failed;
        FD_ZERO(&writable);
        FD_ZERO(&failed);
        FD_SET(s, &writable);
        FD_SET(s, &failed);
        ok = WSAGetLastError() == WSAEWOULDBLOCK &&
             select(0, NULL, &writable, &failed, &(struct timeval){.tv_sec = 1}) > 0 && FD_ISSET(s, &writable);
    }
    if (ok) return (HANDLE)s;
    closesocket(s);
    return NULL;
}

void wsap_win_socket_close(HANDLE socket)
{
    closesocket((SOCKET)socket);
}
