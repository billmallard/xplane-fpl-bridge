/* SPDX-License-Identifier: Apache-2.0 */
#define _CRT_SECURE_NO_WARNINGS
#include "net.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define sock_close closesocket
#define WOULD_BLOCK() (WSAGetLastError() == WSAEWOULDBLOCK)
#define SEND_FLAGS 0
#else
#include <arpa/inet.h>
#include <errno.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define sock_close close
#define WOULD_BLOCK() (errno == EAGAIN || errno == EWOULDBLOCK)
#ifdef MSG_NOSIGNAL
#define SEND_FLAGS MSG_NOSIGNAL
#else
#define SEND_FLAGS 0
#endif
#endif

struct fplb_net {
    sock_t listen_fd;
    sock_t client;
    int port;
    int fresh; /* client accepted, on_connect not yet called */
    char *rx;
    size_t rx_len;
    char *tx;
    size_t tx_len, tx_cap;
};

static int set_nonblock(sock_t s)
{
#ifdef _WIN32
    u_long on = 1;
    return ioctlsocket(s, FIONBIO, &on) == 0;
#else
    int fl = fcntl(s, F_GETFL, 0);
    return fl >= 0 && fcntl(s, F_SETFL, fl | O_NONBLOCK) == 0;
#endif
}

static void no_sigpipe(sock_t s)
{
#if defined(SO_NOSIGPIPE)
    int on = 1;
    setsockopt(s, SOL_SOCKET, SO_NOSIGPIPE, &on, sizeof(on));
#else
    (void)s;
#endif
}

fplb_net *fplb_net_open(const char *bind_addr, int port, char *err, size_t errcap)
{
    fplb_net *n;
    struct sockaddr_in a;
    socklen_t alen = sizeof(a);
    sock_t s;
#ifdef _WIN32
    static int wsa_up = 0;
    if (!wsa_up) {
        WSADATA w;
        if (WSAStartup(MAKEWORD(2, 2), &w) != 0) {
            snprintf(err, errcap, "WSAStartup failed");
            return NULL;
        }
        wsa_up = 1;
    }
#endif
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    if (inet_pton(AF_INET, bind_addr, &a.sin_addr) != 1) {
        snprintf(err, errcap, "bad bind address '%s' (IPv4 dotted quad expected)", bind_addr);
        return NULL;
    }
    s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == BAD_SOCK) {
        snprintf(err, errcap, "socket() failed");
        return NULL;
    }
#ifndef _WIN32
    {
        /* POSIX: allow a quick rebind after X-Plane restarts. On Windows
         * SO_REUSEADDR would let another process steal the port, so not there. */
        int on = 1;
        setsockopt(s, SOL_SOCKET, SO_REUSEADDR, (const char *)&on, sizeof(on));
    }
#endif
    if (bind(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        snprintf(err, errcap, "cannot bind %s:%d (in use, or not an address of this machine)",
                 bind_addr, port);
        sock_close(s);
        return NULL;
    }
    if (listen(s, 4) != 0 || !set_nonblock(s)) {
        snprintf(err, errcap, "listen() failed");
        sock_close(s);
        return NULL;
    }
    getsockname(s, (struct sockaddr *)&a, &alen);
    n = (fplb_net *)calloc(1, sizeof(*n));
    if (!n || !(n->rx = (char *)malloc(FPLB_NET_LINE_MAX + 1))) {
        free(n);
        sock_close(s);
        snprintf(err, errcap, "out of memory");
        return NULL;
    }
    n->listen_fd = s;
    n->client = BAD_SOCK;
    n->port = ntohs(a.sin_port);
    return n;
}

int fplb_net_port(const fplb_net *n) { return n->port; }
int fplb_net_connected(const fplb_net *n) { return n->client != BAD_SOCK; }

static void drop_client(fplb_net *n, fplb_event_fn on_disconnect, void *ctx)
{
    if (n->client == BAD_SOCK) return;
    sock_close(n->client);
    n->client = BAD_SOCK;
    n->rx_len = 0;
    n->tx_len = 0;
    n->fresh = 0;
    if (on_disconnect) on_disconnect(ctx);
}

void fplb_net_send(fplb_net *n, const char *data, size_t len)
{
    if (n->client == BAD_SOCK || n->tx_len == (size_t)-1) return;
    if (n->tx_len + len > FPLB_NET_TXQ_MAX) {
        /* the peer stopped reading; poll drops it */
        n->tx_len = (size_t)-1;
        return;
    }
    if (n->tx_len + len > n->tx_cap) {
        size_t cap = n->tx_cap ? n->tx_cap : 64 * 1024;
        char *p;
        while (cap < n->tx_len + len) cap *= 2;
        p = (char *)realloc(n->tx, cap);
        if (!p) { n->tx_len = (size_t)-1; return; }
        n->tx = p;
        n->tx_cap = cap;
    }
    memcpy(n->tx + n->tx_len, data, len);
    n->tx_len += len;
}

static int flush_tx(fplb_net *n)
{
    size_t off = 0;
    if (n->tx_len == (size_t)-1) return 0;
    while (off < n->tx_len) {
        int chunk = (int)(n->tx_len - off > 65536 ? 65536 : n->tx_len - off);
        int w = (int)send(n->client, n->tx + off, chunk, SEND_FLAGS);
        if (w > 0) { off += (size_t)w; continue; }
        if (w < 0 && WOULD_BLOCK()) break;
        return 0;
    }
    if (off) {
        memmove(n->tx, n->tx + off, n->tx_len - off);
        n->tx_len -= off;
    }
    return 1;
}

void fplb_net_poll(fplb_net *n, fplb_line_fn on_line, fplb_event_fn on_connect,
                   fplb_event_fn on_disconnect, void *ctx)
{
    /* accept: the newest peer wins */
    for (;;) {
        sock_t c = accept(n->listen_fd, NULL, NULL);
        if (c == BAD_SOCK) break;
        if (!set_nonblock(c)) { sock_close(c); continue; }
        no_sigpipe(c);
        {
            int on = 1;
            setsockopt(c, IPPROTO_TCP, TCP_NODELAY, (const char *)&on, sizeof(on));
        }
        drop_client(n, on_disconnect, ctx);
        n->client = c;
        n->fresh = 1;
    }
    if (n->client == BAD_SOCK) return;
    if (n->fresh) {
        n->fresh = 0;
        if (on_connect) on_connect(ctx);
    }

    /* read and dispatch */
    for (;;) {
        char buf[16384];
        int r = (int)recv(n->client, buf, sizeof(buf), 0);
        if (r > 0) {
            int i, start = 0;
            for (i = 0; i < r; i++) {
                if (buf[i] != '\n') continue;
                {
                    size_t part = (size_t)(i - start);
                    if (n->rx_len + part > FPLB_NET_LINE_MAX) {
                        drop_client(n, on_disconnect, ctx);
                        return;
                    }
                    memcpy(n->rx + n->rx_len, buf + start, part);
                    n->rx_len += part;
                    if (n->rx_len && n->rx[n->rx_len - 1] == '\r') n->rx_len--;
                    n->rx[n->rx_len] = 0;
                    if (n->rx_len) on_line(ctx, n->rx, n->rx_len);
                    n->rx_len = 0;
                    if (n->client == BAD_SOCK) return;
                }
                start = i + 1;
            }
            if (start < r) {
                size_t part = (size_t)(r - start);
                if (n->rx_len + part > FPLB_NET_LINE_MAX) {
                    drop_client(n, on_disconnect, ctx);
                    return;
                }
                memcpy(n->rx + n->rx_len, buf + start, part);
                n->rx_len += part;
            }
            continue;
        }
        if (r < 0 && WOULD_BLOCK()) break;
        drop_client(n, on_disconnect, ctx); /* 0 = closed, <0 = error */
        return;
    }

    if (!flush_tx(n)) drop_client(n, on_disconnect, ctx);
}

void fplb_net_close(fplb_net *n)
{
    if (!n) return;
    if (n->client != BAD_SOCK) sock_close(n->client);
    sock_close(n->listen_fd);
    free(n->rx);
    free(n->tx);
    free(n);
}
