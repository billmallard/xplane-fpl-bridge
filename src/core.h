/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The bridge's logic, free of X-Plane and of sockets so it can be tested
 * without the sim. The plugin hands it an `fplb_fms` (the XPLM flight-plan
 * calls, or a fake in the tests) and a send function, then feeds it lines,
 * connect/disconnect events and a clock.
 *
 * What it does, and nothing more (FPLX1 brief section 4.3): push a plan with a
 * rollback copy, roll back, report pilot edits by a 1 Hz hash, report the
 * active entry, set the active entry, say hello, heartbeat. It knows nothing
 * about routes, segments or FIX keys; all translation is fix-gateway's.
 * Wire format: docs/PROTOCOL.md.
 */
#ifndef FPLB_CORE_H
#define FPLB_CORE_H

#include <stddef.h>

#define FPLB_PROTO 1
#define FPLB_VERSION "0.3.0"
/* Largest .fms text pushed or saved. X-Plane plans are a few KB. */
#define FPLB_PLAN_MAX (64 * 1024)

/* XPLMNavFlightPlan values (XPLM410). Plan id = base + device (0 pilot, 1 copilot). */
#define FPLB_FPL_PRIMARY 0
#define FPLB_FPL_APPROACH 2
#define FPLB_N_FPL 4

typedef struct {
    int type; /* XPLMNavType */
    char id[256];
    int alt;
    float lat, lon;
} fplb_entry;

typedef struct {
    void *ctx;
    int api; /* 0: the sim has no XPLM410 flight-plan API (before X-Plane 12.1) */
    int (*count)(void *ctx, int fpl);
    void (*entry)(void *ctx, int fpl, int index, fplb_entry *out);
    int (*get_dest)(void *ctx, int fpl);
    void (*set_dest)(void *ctx, int fpl, int index);
    void (*direct_to)(void *ctx, int fpl, int index);
    void (*load)(void *ctx, int device, const char *text, unsigned len);
    /* XPLMSaveFMSFlightPlan semantics: returns the size needed including the
     * terminating NUL; 0 if the device has no plan. */
    unsigned (*save)(void *ctx, int device, char *buf, unsigned cap);
} fplb_fms;

/* An X-Plane override that fix-gateway sets and the core only ever clears:
 * override_gps (XPSTEER1, XPSTEER2: see fplb_core_set_gps), or the flight
 * director override with X-Plane's servos (ATTX1, ATTWDOG1: see
 * fplb_core_set_fd). */
typedef struct {
    void *ctx;
    /* nonzero while the override is set */
    int (*get)(void *ctx);
    /* let go of it; `why` is for the log */
    void (*clear)(void *ctx, const char *why);
} fplb_override;

typedef fplb_override fplb_gps;

typedef struct {
    int xplane;  /* e.g. 12400 */
    int xplm;    /* e.g. 420 */
    char aircraft[256];
} fplb_sim_info;

typedef void (*fplb_send_fn)(void *ctx, const char *data, size_t len);

typedef enum { FPLB_IDLE = 0, FPLB_PUSHING, FPLB_ROLLING_BACK } fplb_pending;

typedef struct {
    fplb_fms fms;
    fplb_send_fn send;
    void *send_ctx;
    double settle_s;
    int connected;
    fplb_sim_info info; /* as of the latest connect */

    long long gen; /* latest plan generation, the bridge's or our own bump */

    fplb_pending pending;
    long long pending_gen;
    int pending_device;
    double pending_due;

    char *rb_text; /* the plan before the latest push */
    unsigned rb_len;
    int rb_device;
    int rb_valid;
    int rb_dest[FPLB_N_FPL];

    unsigned long long base_hash;
    int base_valid;
    double next_edit_check;

    int last_dest[FPLB_N_FPL];
    int last_count[FPLB_N_FPL];
    int active_valid;

    double next_hb;
    long long hb_seq;

    fplb_gps gps;       /* gps.clear NULL: no watchdog */
    double watchdog_s;
    double last_rx;     /* the latest line from fix-gateway */
    int gw_steers;      /* fix-gateway's latest hb said it steers */
    fplb_override fd;   /* fd.clear NULL: no flight director watchdog */
    int gw_fd;          /* fix-gateway's latest hb said it holds the flight director */

    char *scratch; /* FPLB_PLAN_MAX + 1 */
} fplb_core;

/* settle_s: wait after a load before reading back (navaid references fill in
 * up to a second later; the bench waits 4 s). Returns 0 on allocation failure. */
int fplb_core_init(fplb_core *c, const fplb_fms *fms, fplb_send_fn send, void *send_ctx,
                   double settle_s);
void fplb_core_free(fplb_core *c);
/* The override_gps watchdog (XPSTEER2). Once fix-gateway's heartbeat says it
 * steers, the flag is cleared if the link then drops or carries no line for
 * watchdog_s, so X-Plane's autopilot stops flying a frozen needle when the
 * gateway dies. The core never sets the flag, and leaves it alone unless the
 * gateway said it steers. */
void fplb_core_set_gps(fplb_core *c, const fplb_gps *gps, double watchdog_s);
/* The flight director watchdog (ATTWDOG1), on the same heartbeat and timeout.
 * While fix-gateway's xplane_inner flies X-Plane's servos through
 * override_flightdir, its hb says fd 1. If the link then drops or goes quiet,
 * fd.clear turns the servos off and clears the override, so X-Plane does not
 * fly the last pitch and bank written (XPB-035). The same rules as the GPS. */
void fplb_core_set_fd(fplb_core *c, const fplb_override *fd, double watchdog_s);

void fplb_core_on_connect(fplb_core *c, const fplb_sim_info *info, double now);
void fplb_core_on_disconnect(fplb_core *c);
void fplb_core_on_line(fplb_core *c, const char *line, double now);
/* Call often (the plugin calls it at 10 Hz). */
void fplb_core_tick(fplb_core *c, double now);

#endif
