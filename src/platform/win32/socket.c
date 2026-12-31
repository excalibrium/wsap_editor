/* The compatibility header poll.h and winsock2.h both declare struct pollfd, so the
 * streams in pipe.c use sockets only through these functions. */
#include <winsock2.h>
#include <ws2tcpip.h>
#include <iphlpapi.h>
#include "platform/win32/child.h"

static INIT_ONCE sockets_once = INIT_ONCE_STATIC_INIT;

static BOOL CALLBACK init_sockets(PINIT_ONCE once, PVOID param, PVOID *context)
{
    (void)once;
    (void)param;
    (void)context;
    WSADATA data;
    return WSAStartup(MAKEWORD(2, 2), &data) == 0;
}

static bool start_sockets(void)
{
    return InitOnceExecuteOnce(&sockets_once, init_sockets, NULL, NULL) != FALSE;
}

HANDLE wsap_win_socket_open(int port, bool ipv6)
{
    if (port <= 0 || port > UINT16_MAX || !start_sockets()) return NULL;
    struct sockaddr_in v4 = {.sin_family = AF_INET, .sin_port = htons((u_short)port),
                             .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    struct sockaddr_in6 v6 = {.sin6_family = AF_INET6, .sin6_port = htons((u_short)port),
                              .sin6_addr = IN6ADDR_LOOPBACK_INIT};
    SOCKET s = WSASocketW(ipv6 ? AF_INET6 : AF_INET, SOCK_STREAM, IPPROTO_TCP, NULL, 0,
                          WSA_FLAG_OVERLAPPED | WSA_FLAG_NO_HANDLE_INHERIT);
    if (s == INVALID_SOCKET) return NULL;
    /* Without this, Windows holds back a short request until the answer to the previous one. */
    (void)setsockopt(s, IPPROTO_TCP, TCP_NODELAY, (const char *)&(int){1}, sizeof(int));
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
             select(0, NULL, &writable, &failed, &(struct timeval){.tv_sec = 1}) > 0 &&
             FD_ISSET(s, &writable) && !FD_ISSET(s, &failed);
    }
    if (ok) return (HANDLE)s;
    closesocket(s);
    return NULL;
}

void wsap_win_socket_close(HANDLE socket)
{
    closesocket((SOCKET)socket);
}

int wsap_free_loopback_port(void)
{
    struct sockaddr_in address = {.sin_family = AF_INET, .sin_addr.s_addr = htonl(INADDR_LOOPBACK)};
    int size = sizeof(address);
    if (!start_sockets()) return 0;
    SOCKET s = socket(AF_INET, SOCK_STREAM, 0);
    if (s == INVALID_SOCKET) return 0;
    bool ok = !bind(s, (struct sockaddr *)&address, sizeof(address)) &&
              !getsockname(s, (struct sockaddr *)&address, &size);
    closesocket(s);
    return ok ? ntohs(address.sin_port) : 0;
}

void wsap_socket_acknowledge(wsap_pipe stream)
{
    (void)stream;
}

size_t wsap_process_ports(int pid, uint16_t *ports, size_t capacity)
{
    if (pid <= 0 || !ports || !capacity) return 0;
    size_t count = 0;
    static const ULONG families[] = {AF_INET, AF_INET6};
    for (size_t f = 0; f < 2; f++) {
        DWORD size = 0;
        void *table = NULL;
        /* The table can grow between the two calls. */
        for (int i = 0; i < 4; i++) {
            DWORD error = GetExtendedTcpTable(table, &size, FALSE, families[f], TCP_TABLE_OWNER_PID_LISTENER, 0);
            if (!error && table) break;
            free(table);
            table = error == ERROR_INSUFFICIENT_BUFFER ? malloc(size) : NULL;
            if (!table) break;
        }
        const MIB_TCPTABLE_OWNER_PID *v4 = table;
        const MIB_TCP6TABLE_OWNER_PID *v6 = table;
        DWORD rows = table ? *(const DWORD *)table : 0;
        for (DWORD i = 0; i < rows; i++) {
            DWORD owner = f ? v6->table[i].dwOwningPid : v4->table[i].dwOwningPid;
            uint16_t port = ntohs((u_short)(f ? v6->table[i].dwLocalPort : v4->table[i].dwLocalPort));
            bool known = owner != (DWORD)pid;
            for (size_t j = 0; !known && j < count; j++) known = ports[j] == port;
            if (!known && count < capacity) ports[count++] = port;
        }
        free(table);
    }
    return count;
}
