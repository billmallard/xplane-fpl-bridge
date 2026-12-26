/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * xplane-fpl-bridge -- the X-Plane half of flight plan crossfill.
 *
 * X-Plane's flight plan can only be read or written from inside X-Plane, so
 * this plugin exposes it to fix-gateway over a TCP line protocol
 * (docs/PROTOCOL.md). It is deliberately thin: load, save, read back, report
 * edits and the active entry. Every decision about routes lives in
 * fix-gateway's xplane plugin, where it can be tested without the sim.
 *
 * The flight plan calls (XPLMLoadFMSFlightPlan and friends, XPLM410) exist
 * only in X-Plane 12.1 and later. They are looked up at start rather than
 * linked, so on an older X-Plane the plugin still loads and says so in its
 * hello, instead of failing to load with a dialog nobody can act on.
 *
 * The flight plan code started from xplane-bench's xpbench.c (Apache-2.0,
 * https://github.com/billmallard/xplane-bench); see NOTICE.
 */
#define _CRT_SECURE_NO_WARNINGS
#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "XPLMDataAccess.h"
#include "XPLMDefs.h"
#include "XPLMNavigation.h"
#include "XPLMPlanes.h"
#include "XPLMPlugin.h"
#include "XPLMProcessing.h"
#include "XPLMUtilities.h"

#include "core.h"
#include "net.h"

#define LOOP_PERIOD_S 0.1f
#define RETRY_BIND_S 5.0
#define DEFAULT_BIND "127.0.0.1"
#define DEFAULT_PORT 49820
#define DEFAULT_SETTLE_MS 4000
/* fix-gateway's heartbeat is once a second (XPSTEER2) */
#define DEFAULT_WATCHDOG_MS 2000

/* ---- XPLM410 flight plan API, resolved at start ------------------------ */

typedef int (*count_f)(int);
typedef int (*get_dest_f)(int);
typedef void (*set_idx_f)(int, int);
typedef void (*entry_info_f)(int, int, XPLMNavType *, char *, XPLMNavRef *, int *, float *, float *);
typedef void (*load_f)(int, const char *, unsigned int);
typedef unsigned int (*save_f)(int, char *, unsigned int);

static count_f p_count;
static get_dest_f p_get_dest;
static set_idx_f p_set_dest, p_direct_to;
static entry_info_f p_entry_info;
static load_f p_load;
static save_f p_save;

static int resolve_api(void)
{
    p_count = (count_f)XPLMFindSymbol("XPLMCountFMSFlightPlanEntries");
    p_get_dest = (get_dest_f)XPLMFindSymbol("XPLMGetDestinationFMSFlightPlanEntry");
    p_set_dest = (set_idx_f)XPLMFindSymbol("XPLMSetDestinationFMSFlightPlanEntry");
    p_direct_to = (set_idx_f)XPLMFindSymbol("XPLMSetDirectToFMSFlightPlanEntry");
    p_entry_info = (entry_info_f)XPLMFindSymbol("XPLMGetFMSFlightPlanEntryInfo");
    p_load = (load_f)XPLMFindSymbol("XPLMLoadFMSFlightPlan");
    p_save = (save_f)XPLMFindSymbol("XPLMSaveFMSFlightPlan");
    return p_count && p_get_dest && p_set_dest && p_direct_to && p_entry_info && p_load && p_save;
}

static int x_count(void *ctx, int fpl) { (void)ctx; return p_count ? p_count(fpl) : 0; }
static int x_get_dest(void *ctx, int fpl) { (void)ctx; return p_get_dest ? p_get_dest(fpl) : -1; }
static void x_set_dest(void *ctx, int fpl, int i) { (void)ctx; if (p_set_dest) p_set_dest(fpl, i); }
static void x_direct_to(void *ctx, int fpl, int i) { (void)ctx; if (p_direct_to) p_direct_to(fpl, i); }
static void x_entry(void *ctx, int fpl, int i, fplb_entry *e)
{
    XPLMNavType type = xplm_Nav_Unknown;
    XPLMNavRef ref = XPLM_NAV_NOT_FOUND; /* see the header's pre-11.31 warning */
    (void)ctx;
    if (!p_entry_info) return;
    p_entry_info(fpl, i, &type, e->id, &ref, &e->alt, &e->lat, &e->lon);
    e->type = (int)type;
}
static void x_load(void *ctx, int device, const char *text, unsigned len)
{
    (void)ctx;
    if (p_load) p_load(device, text, len);
}
static unsigned x_save(void *ctx, int device, char *buf, unsigned cap)
{
    (void)ctx;
    return p_save ? p_save(device, buf, cap) : 0;
}

/* ---- override_gps, cleared when the gateway that steered is gone -------- */

static XPLMDataRef override_gps;

static int x_gps_get(void *ctx) { (void)ctx; return override_gps ? XPLMGetDatai(override_gps) : 0; }

static void logf_(const char *fmt, const char *a, int b);

static void x_gps_clear(void *ctx, const char *why)
{
    (void)ctx;
    if (!override_gps) return;
    XPLMSetDatai(override_gps, 0);
    logf_("override_gps cleared: %s; X-Plane's navigator has the needle again", why, 0);
}

/* ---- the flight director override and X-Plane's servos, let go of the
 * same way when the gateway whose inner loop flew them is gone (ATTWDOG1) - */

static const char *const FD_OVERRIDES[] = {
    "sim/operation/override/override_flightdir",
    "sim/operation/override/override_flightdir_ptch",
    "sim/operation/override/override_flightdir_roll",
};
#define N_FD (sizeof(FD_OVERRIDES) / sizeof(FD_OVERRIDES[0]))
static XPLMDataRef override_fd[N_FD];
static XPLMCommandRef servos_fdir_off;

static int x_fd_get(void *ctx)
{
    size_t i;
    (void)ctx;
    for (i = 0; i < N_FD; i++)
        if (override_fd[i] && XPLMGetDatai(override_fd[i])) return 1;
    return 0;
}

static void x_fd_clear(void *ctx, const char *why)
{
    size_t i;
    (void)ctx;
    /* servos first, so X-Plane's own flight director mode never flies */
    XPLMCommandOnce(servos_fdir_off);
    for (i = 0; i < N_FD; i++)
        if (override_fd[i] && XPLMGetDatai(override_fd[i])) XPLMSetDatai(override_fd[i], 0);
    logf_("flight director override cleared, servos off: %s; the pilot has the airplane", why, 0);
}

/* ---- state ------------------------------------------------------------- */

static fplb_core core;
static int core_ok = 0;
static fplb_net *net = NULL;
static char cfg_bind[64] = DEFAULT_BIND;
static int cfg_port = DEFAULT_PORT;
static int cfg_settle_ms = DEFAULT_SETTLE_MS;
static int cfg_watchdog_ms = DEFAULT_WATCHDOG_MS;
static double next_bind_try = 0.0;
static int bind_failed_logged = 0;

static void logf_(const char *fmt, const char *a, int b)
{
    char line[512];
    char msg[400];
    snprintf(msg, sizeof(msg), fmt, a, b);
    snprintf(line, sizeof(line), "xplane-fpl-bridge: %s\n", msg);
    XPLMDebugString(line);
}

/* ---- config: <plugin folder>/config.txt, "key = value" lines ----------- */

static void plugin_folder(char *out, size_t cap)
{
    char path[1024] = {0};
    char *slash;
    int k;
    XPLMGetPluginInfo(XPLMGetMyID(), NULL, path, NULL, NULL);
    /* .../plugins/xplane-fpl-bridge/64/win.xpl -> .../plugins/xplane-fpl-bridge */
    for (k = 0; k < 2; k++) {
        slash = strrchr(path, '/');
        if (!slash) slash = strrchr(path, '\\');
        if (slash) *slash = 0;
    }
    snprintf(out, cap, "%s", path);
}

static char *trim(char *s)
{
    char *e;
    while (isspace((unsigned char)*s)) s++;
    e = s + strlen(s);
    while (e > s && isspace((unsigned char)e[-1])) *--e = 0;
    return s;
}

static void read_config(void)
{
    char dir[1024], path[1100], line[256];
    FILE *f;
    plugin_folder(dir, sizeof(dir));
    snprintf(path, sizeof(path), "%s/config.txt", dir);
    f = fopen(path, "r");
    if (!f) {
        logf_("no %s, using defaults", path, 0);
        return;
    }
    while (fgets(line, sizeof(line), f)) {
        char *eq, *k, *v, *hash = strchr(line, '#');
        if (hash) *hash = 0;
        eq = strchr(line, '=');
        if (!eq) continue;
        *eq = 0;
        k = trim(line);
        v = trim(eq + 1);
        if (strcmp(k, "bind") == 0 && *v) snprintf(cfg_bind, sizeof(cfg_bind), "%s", v);
        else if (strcmp(k, "port") == 0) cfg_port = atoi(v);
        else if (strcmp(k, "settle_ms") == 0) cfg_settle_ms = atoi(v);
        else if (strcmp(k, "watchdog_ms") == 0) cfg_watchdog_ms = atoi(v);
    }
    fclose(f);
    if (cfg_port <= 0 || cfg_port > 65535) cfg_port = DEFAULT_PORT;
    if (cfg_settle_ms < 0 || cfg_settle_ms > 60000) cfg_settle_ms = DEFAULT_SETTLE_MS;
    if (cfg_watchdog_ms < 500 || cfg_watchdog_ms > 60000) cfg_watchdog_ms = DEFAULT_WATCHDOG_MS;
}

/* ---- callbacks --------------------------------------------------------- */

static void on_send(void *ctx, const char *data, size_t len)
{
    (void)ctx;
    if (net) fplb_net_send(net, data, len);
}

static void on_line(void *ctx, const char *line, size_t len)
{
    (void)ctx;
    (void)len;
    fplb_core_on_line(&core, line, XPLMGetElapsedTime());
}

static void on_connect(void *ctx)
{
    fplb_sim_info info;
    char file[256] = {0}, path[512] = {0};
    XPLMHostApplicationID host;
    (void)ctx;
    memset(&info, 0, sizeof(info));
    XPLMGetVersions(&info.xplane, &info.xplm, &host);
    XPLMGetNthAircraftModel(0, file, path);
    snprintf(info.aircraft, sizeof(info.aircraft), "%s", file);
    XPLMDebugString("xplane-fpl-bridge: client connected\n");
    fplb_core_on_connect(&core, &info, XPLMGetElapsedTime());
}

static void on_disconnect(void *ctx)
{
    (void)ctx;
    XPLMDebugString("xplane-fpl-bridge: client disconnected\n");
    fplb_core_on_disconnect(&core);
}

static void try_listen(double now)
{
    char err[256];
    if (net || now < next_bind_try) return;
    net = fplb_net_open(cfg_bind, cfg_port, err, sizeof(err));
    if (net) {
        logf_("listening on %s:%d", cfg_bind, fplb_net_port(net));
        bind_failed_logged = 0;
    } else {
        next_bind_try = now + RETRY_BIND_S;
        if (!bind_failed_logged) logf_("%s -- retrying every 5 s", err, 0);
        bind_failed_logged = 1;
    }
}

static float flight_loop(float since_last, float since_loop, int counter, void *ref)
{
    double now = XPLMGetElapsedTime();
    (void)since_last; (void)since_loop; (void)counter; (void)ref;
    if (!core_ok) return 0.0f; /* stop calling */
    try_listen(now);
    if (net) fplb_net_poll(net, on_line, on_connect, on_disconnect, NULL);
    fplb_core_tick(&core, now);
    if (net) fplb_net_poll(net, on_line, on_connect, on_disconnect, NULL); /* flush */
    return LOOP_PERIOD_S;
}

/* ---- XPLM entry points ------------------------------------------------- */

PLUGIN_API int XPluginStart(char *outName, char *outSig, char *outDesc)
{
    fplb_fms fms;
    strcpy(outName, "xplane-fpl-bridge");
    strcpy(outSig, "org.aerocommons.xplane-fpl-bridge");
    strcpy(outDesc, "Flight plan crossfill with fix-gateway: load, save, read back, edits, active entry; "
                    "clears the overrides a fix-gateway set when it goes silent.");
    XPLMEnableFeature("XPLM_USE_NATIVE_PATHS", 1);

    memset(&fms, 0, sizeof(fms));
    fms.api = resolve_api();
    fms.count = x_count;
    fms.entry = x_entry;
    fms.get_dest = x_get_dest;
    fms.set_dest = x_set_dest;
    fms.direct_to = x_direct_to;
    fms.load = x_load;
    fms.save = x_save;
    if (!fms.api)
        XPLMDebugString("xplane-fpl-bridge: this X-Plane has no flight plan API (12.1 or later "
                        "needed); the plugin will say so to fix-gateway and do nothing else\n");

    read_config();
    core_ok = fplb_core_init(&core, &fms, on_send, NULL, cfg_settle_ms / 1000.0);
    if (!core_ok) {
        XPLMDebugString("xplane-fpl-bridge: out of memory at start\n");
        return 0;
    }
    override_gps = XPLMFindDataRef("sim/operation/override/override_gps");
    if (override_gps) {
        fplb_gps gps;
        gps.ctx = NULL;
        gps.get = x_gps_get;
        gps.clear = x_gps_clear;
        fplb_core_set_gps(&core, &gps, cfg_watchdog_ms / 1000.0);
    } else {
        XPLMDebugString("xplane-fpl-bridge: no override_gps dataref; the steering watchdog is off\n");
    }
    {
        size_t i;
        int all = 1;
        for (i = 0; i < N_FD; i++) {
            override_fd[i] = XPLMFindDataRef(FD_OVERRIDES[i]);
            if (!override_fd[i]) all = 0;
        }
        servos_fdir_off = XPLMFindCommand("sim/autopilot/servos_fdir_off");
        if (all && servos_fdir_off) {
            fplb_override fd;
            fd.ctx = NULL;
            fd.get = x_fd_get;
            fd.clear = x_fd_clear;
            fplb_core_set_fd(&core, &fd, cfg_watchdog_ms / 1000.0);
        } else {
            XPLMDebugString("xplane-fpl-bridge: no flight director override datarefs or "
                            "servos_fdir_off command; the flight director watchdog is off\n");
        }
    }
    logf_("version %s, protocol %d", FPLB_VERSION, FPLB_PROTO);
    return 1;
}

PLUGIN_API void XPluginStop(void)
{
    fplb_core_free(&core);
    core_ok = 0;
}

PLUGIN_API int XPluginEnable(void)
{
    next_bind_try = 0.0;
    XPLMRegisterFlightLoopCallback(flight_loop, -1.0f, NULL);
    return 1;
}

PLUGIN_API void XPluginDisable(void)
{
    XPLMUnregisterFlightLoopCallback(flight_loop, NULL);
    if (net) {
        fplb_net_close(net);
        net = NULL;
        fplb_core_on_disconnect(&core);
    }
}

PLUGIN_API void XPluginReceiveMessage(XPLMPluginID from, int msg, void *param)
{
    (void)from; (void)msg; (void)param;
}
