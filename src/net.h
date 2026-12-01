/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * Non-blocking TCP server for one client, newline-framed. Everything runs on
 * the caller's thread (X-Plane's flight loop), so there is no locking.
 *
 * A new connection replaces the old one: a bridge that restarted leaves a
 * half-open socket behind, and the newest peer is the live one.
 */
#ifndef FPLB_NET_H
#define FPLB_NET_H

#include <stddef.h>

typedef struct fplb_net fplb_net;

typedef void (*fplb_line_fn)(void *ctx, const char *line, size_t len);
typedef void (*fplb_event_fn)(void *ctx);

/* Listen on IPv4 `bind_addr`:`port` (port 0 picks a free one). Returns NULL
 * and writes a reason into `err` on failure. */
fplb_net *fplb_net_open(const char *bind_addr, int port, char *err, size_t errcap);

/* The port actually bound. */
int fplb_net_port(const fplb_net *n);

/* Accept, read, dispatch complete lines (without the newline), flush queued
 * output. `on_connect` runs once per new client, before its lines. */
void fplb_net_poll(fplb_net *n, fplb_line_fn on_line, fplb_event_fn on_connect,
                   fplb_event_fn on_disconnect, void *ctx);

int fplb_net_connected(const fplb_net *n);

/* Queue bytes for the current client (dropped if none). */
void fplb_net_send(fplb_net *n, const char *data, size_t len);

void fplb_net_close(fplb_net *n);

/* Largest line accepted from the client; a longer one drops the client. */
#define FPLB_NET_LINE_MAX (512 * 1024)
/* Most bytes queued for a slow client before it is dropped. */
#define FPLB_NET_TXQ_MAX (4 * 1024 * 1024)

#endif
