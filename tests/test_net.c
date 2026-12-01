/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Definition of done item 2 (FPLX3): bound to loopback, the plugin refuses a
 * connection to the host's LAN address. Also: a loopback client gets through,
 * lines are framed both ways, and a newer client replaces an older one.
 *
 * Exits 77 (skipped) when the host has no non-loopback IPv4 address.
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdlib.h>

#include "check.h"
#include "net.h"

#ifdef _WIN32
#include <winsock2.h>
#include <ws2tcpip.h>
typedef SOCKET sock_t;
#define BAD_SOCK INVALID_SOCKET
#define sock_close closesocket
static void nap(int ms) { Sleep(ms); }
#else
#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <unistd.h>
typedef int sock_t;
#define BAD_SOCK (-1)
#define sock_close close
static void nap(int ms) { usleep(ms * 1000); }
#endif

/* The address this host would use to reach the internet. A UDP connect sends
 * nothing; it only picks the route. */
static int lan_address(char *out, size_t cap)
{
    struct sockaddr_in a, me;
    socklen_t len = sizeof(me);
    sock_t s = socket(AF_INET, SOCK_DGRAM, 0);
    if (s == BAD_SOCK) return 0;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons(53);
    inet_pton(AF_INET, "192.0.2.1", &a.sin_addr); /* TEST-NET-1, never answered */
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0 ||
        getsockname(s, (struct sockaddr *)&me, &len) != 0) {
        sock_close(s);
        return 0;
    }
    sock_close(s);
    if ((ntohl(me.sin_addr.s_addr) >> 24) == 127 || me.sin_addr.s_addr == 0) return 0;
    inet_ntop(AF_INET, &me.sin_addr, out, (socklen_t)cap);
    return 1;
}

static sock_t dial(const char *ip, int port)
{
    struct sockaddr_in a;
    sock_t s = socket(AF_INET, SOCK_STREAM, IPPROTO_TCP);
    if (s == BAD_SOCK) return BAD_SOCK;
    memset(&a, 0, sizeof(a));
    a.sin_family = AF_INET;
    a.sin_port = htons((unsigned short)port);
    inet_pton(AF_INET, ip, &a.sin_addr);
    if (connect(s, (struct sockaddr *)&a, sizeof(a)) != 0) {
        sock_close(s);
        return BAD_SOCK;
    }
    return s;
}

static char got[4096];
static int connects, disconnects;
static void on_line(void *ctx, const char *line, size_t len)
{
    fplb_net *n = (fplb_net *)ctx;
    strncat(got, line, sizeof(got) - strlen(got) - 2);
    strcat(got, "|");
    (void)len;
    fplb_net_send(n, "echo\n", 5);
}
static void on_connect(void *ctx) { (void)ctx; connects++; }
static void on_disconnect(void *ctx) { (void)ctx; disconnects++; }

static void pump(fplb_net *n, int times)
{
    int i;
    for (i = 0; i < times; i++) {
        fplb_net_poll(n, on_line, on_connect, on_disconnect, n);
        nap(10);
    }
}

int main(void)
{
    char err[256], lan[64];
    fplb_net *n;
    int port;
    sock_t c1, c2;
    char buf[64];
    int r;

    n = fplb_net_open("127.0.0.1", 0, err, sizeof(err));
    if (!n) {
        fprintf(stderr, "open failed: %s\n", err);
        return 1;
    }
    port = fplb_net_port(n);
    CHECK(port > 0);

    /* the definition-of-done check */
    if (!lan_address(lan, sizeof(lan))) {
        printf("test_net: no non-loopback IPv4 address on this host; skipped\n");
        fplb_net_close(n);
        return 77;
    }
    printf("test_net: listening on 127.0.0.1:%d, dialing %s:%d\n", port, lan, port);
    c1 = dial(lan, port);
    CHECK(c1 == BAD_SOCK); /* refused: nothing listens on the LAN address */
    if (c1 != BAD_SOCK) sock_close(c1);
    pump(n, 3);
    CHECK(connects == 0);

    /* loopback gets through, framed both ways, CRLF tolerated */
    c1 = dial("127.0.0.1", port);
    CHECK(c1 != BAD_SOCK);
    send(c1, "{\"op\":\"hello\"}\r\n{\"op\":", 22, 0);
    pump(n, 5);
    send(c1, "\"get\"}\n", 7, 0);
    pump(n, 5);
    CHECK(connects == 1);
    CHECK_STR(got, "{\"op\":\"hello\"}|{\"op\":\"get\"}|");
    r = (int)recv(c1, buf, sizeof(buf) - 1, 0);
    CHECK(r == 10); /* two echoes */
    if (r > 0) { buf[r] = 0; CHECK_STR(buf, "echo\necho\n"); }

    /* a newer client replaces the older one */
    c2 = dial("127.0.0.1", port);
    CHECK(c2 != BAD_SOCK);
    pump(n, 5);
    CHECK(connects == 2);
    CHECK(disconnects == 1);
    CHECK(fplb_net_connected(n));
    r = (int)recv(c1, buf, sizeof(buf), 0);
    CHECK(r <= 0); /* closed by the server */

    sock_close(c1);
    sock_close(c2);
    pump(n, 5);
    CHECK(!fplb_net_connected(n));
    fplb_net_close(n);

    /* a bad bind address is a clear error, not a crash */
    CHECK(fplb_net_open("not-an-ip", 0, err, sizeof(err)) == NULL);
    CHECK_HAS(err, "bad bind address");

    CHECK_DONE("test_net");
}
