/*
 * SPDX-License-Identifier: Apache-2.0
 *
 * The core against a fake sim. The fake's "flight plan text" is a list of
 * lines: "P <id>" adds a primary entry, "A <id>" an approach entry. Loading
 * text replaces device 0's plans, as XPLMLoadFMSFlightPlan does.
 */
#define _CRT_SECURE_NO_WARNINGS
#include <stdlib.h>

#include "check.h"
#include "core.h"
#include "json.h"

#define MAXE 64

typedef struct {
    char text[2][4096];
    char ids[FPLB_N_FPL][MAXE][16];
    int count[FPLB_N_FPL];
    int dest[FPLB_N_FPL];
    int loads;
} fake_sim;

static fake_sim sim;
/* what the navigator recomputes by itself while flying: coordinates and altitudes */
static float jitter_deg;
static int jitter_alt;

static int f_count(void *ctx, int fpl) { (void)ctx; return sim.count[fpl]; }
static void f_entry(void *ctx, int fpl, int i, fplb_entry *e)
{
    (void)ctx;
    e->type = 512; /* xplm_Nav_Fix */
    strcpy(e->id, sim.ids[fpl][i]);
    e->alt = 3000 + jitter_alt;
    e->lat = 34.5f + (float)i + jitter_deg;
    e->lon = -120.0f;
}
static int f_get_dest(void *ctx, int fpl) { (void)ctx; return sim.dest[fpl]; }
static void f_set_dest(void *ctx, int fpl, int i) { (void)ctx; sim.dest[fpl] = i; }
static void f_direct(void *ctx, int fpl, int i) { (void)ctx; sim.dest[fpl] = i; }
static void f_load(void *ctx, int device, const char *text, unsigned len)
{
    char buf[4096];
    char *line;
    (void)ctx;
    sim.loads++;
    memcpy(sim.text[device], text, len);
    sim.text[device][len] = 0;
    sim.count[FPLB_FPL_PRIMARY + device] = sim.count[FPLB_FPL_APPROACH + device] = 0;
    memcpy(buf, text, len);
    buf[len] = 0;
    for (line = strtok(buf, "\n"); line; line = strtok(NULL, "\n")) {
        int fpl = line[0] == 'P' ? FPLB_FPL_PRIMARY + device : line[0] == 'A' ? FPLB_FPL_APPROACH + device : -1;
        if (fpl < 0 || strlen(line) < 3) continue;
        strncpy(sim.ids[fpl][sim.count[fpl]++], line + 2, 15);
    }
    sim.dest[FPLB_FPL_PRIMARY + device] = sim.count[FPLB_FPL_PRIMARY + device] > 1 ? 1 : 0;
    sim.dest[FPLB_FPL_APPROACH + device] = 0;
}
static unsigned f_save(void *ctx, int device, char *buf, unsigned cap)
{
    unsigned need = (unsigned)strlen(sim.text[device]) + 1;
    (void)ctx;
    if (need == 1) return 0;
    memcpy(buf, sim.text[device], need <= cap ? need : cap);
    return need;
}

/* captured output */
static char out[1 << 20];
static size_t out_len;
static void f_send(void *ctx, const char *data, size_t len)
{
    (void)ctx;
    if (out_len + len < sizeof(out)) {
        memcpy(out + out_len, data, len);
        out_len += len;
        out[out_len] = 0;
    }
}
static void clear_out(void) { out_len = 0; out[0] = 0; }

/* the last line whose type is `type`, copied into `line`; 1 if found */
static int last_of(const char *type, char *line, size_t cap)
{
    char want[64];
    const char *p = out, *found = NULL;
    snprintf(want, sizeof(want), "{\"type\":\"%s\"", type);
    while ((p = strstr(p, want)) != NULL) { found = p; p++; }
    if (!found) return 0;
    {
        const char *nl = strchr(found, '\n');
        size_t n = nl ? (size_t)(nl - found) : strlen(found);
        if (n >= cap) n = cap - 1;
        memcpy(line, found, n);
        line[n] = 0;
    }
    return 1;
}
static int count_of(const char *type)
{
    char want[64];
    const char *p = out;
    int n = 0;
    snprintf(want, sizeof(want), "{\"type\":\"%s\"", type);
    while ((p = strstr(p, want)) != NULL) { n++; p++; }
    return n;
}

/* X-Plane's override_gps, as fix-gateway's UDP writes leave it */
static int gps_flag;
static int gps_clears;
static char gps_why[128];
static int g_get(void *ctx) { (void)ctx; return gps_flag; }
static void g_clear(void *ctx, const char *why)
{
    (void)ctx;
    gps_flag = 0;
    gps_clears++;
    snprintf(gps_why, sizeof(gps_why), "%s", why);
}

/* X-Plane's flight director override and servos, as xplane_inner leaves them */
static int fd_flag;
static int fd_clears;
static char fd_why[128];
static int d_get(void *ctx) { (void)ctx; return fd_flag; }
static void d_clear(void *ctx, const char *why)
{
    (void)ctx;
    fd_flag = 0;
    fd_clears++;
    snprintf(fd_why, sizeof(fd_why), "%s", why);
}

static fplb_fms make_fms(int api)
{
    fplb_fms f;
    memset(&f, 0, sizeof(f));
    f.api = api;
    f.count = f_count;
    f.entry = f_entry;
    f.get_dest = f_get_dest;
    f.set_dest = f_set_dest;
    f.direct_to = f_direct;
    f.load = f_load;
    f.save = f_save;
    return f;
}

int main(void)
{
    fplb_core c;
    fplb_fms fms = make_fms(1);
    fplb_sim_info info;
    char line[8192];
    long long v;
    double t = 100.0;

    memset(&sim, 0, sizeof(sim));
    memset(&info, 0, sizeof(info));
    info.xplane = 12400;
    info.xplm = 420;
    strcpy(info.aircraft, "Cirrus SR22.acf");
    f_load(NULL, 0, "P KSBA\nP RZS\nP GVO\n", 18);
    sim.loads = 0;

    CHECK(fplb_core_init(&c, &fms, f_send, NULL, 4.0));

    /* connect: hello, a plan snapshot, the active entries */
    fplb_core_on_connect(&c, &info, t);
    CHECK(last_of("hello", line, sizeof(line)));
    CHECK_HAS(line, "\"proto\":1");
    CHECK_HAS(line, "\"xplane\":12400");
    CHECK_HAS(line, "\"aircraft\":\"Cirrus SR22.acf\"");
    CHECK_HAS(line, "\"api\":true");
    CHECK_HAS(line, "\"settle_ms\":4000");
    CHECK(last_of("plan", line, sizeof(line)));
    CHECK_HAS(line, "\"reason\":\"connect\"");
    CHECK_HAS(line, "\"id\":\"RZS\"");
    CHECK_HAS(line, "\"dest\":{\"primary\":1,\"approach\":0}");
    CHECK(last_of("active", line, sizeof(line)));
    CHECK_HAS(line, "\"dest\":[1,0,0,0]");
    CHECK_HAS(line, "\"count\":[3,0,0,0]");

    /* push: ack now, loaded now, read back only after the settle time */
    clear_out();
    fplb_core_on_line(&c, "{\"op\":\"push\",\"gen\":7,\"plan\":\"P KSBA\\nP RZS\\nP GVO\\nP AVOLS\\nP KSMX\\nA RW30\\n\"}", t);
    CHECK(last_of("ack", line, sizeof(line)));
    CHECK_HAS(line, "\"op\":\"push\",\"gen\":7");
    CHECK(sim.loads == 1);
    CHECK(sim.count[0] == 5 && sim.count[2] == 1);
    fplb_core_tick(&c, t + 3.9);
    CHECK(count_of("pushed") == 0);
    /* a second push while the first settles is refused */
    fplb_core_on_line(&c, "{\"op\":\"push\",\"gen\":8,\"plan\":\"P X\\n\"}", t + 3.9);
    CHECK(last_of("error", line, sizeof(line)));
    CHECK_HAS(line, "\"code\":\"busy\"");
    CHECK(sim.loads == 1);
    fplb_core_tick(&c, t + 4.0);
    CHECK(last_of("pushed", line, sizeof(line)));
    CHECK_HAS(line, "\"gen\":7");
    CHECK_HAS(line, "\"id\":\"AVOLS\"");
    CHECK_HAS(line, "\"approach\":[{\"type\":512,\"id\":\"RW30\"");
    CHECK(json_get_int(line, "gen", &v) == 1 && v == 7);

    /* the pushed plan is the new baseline: no edit is reported for it */
    t += 4.0;
    clear_out();
    fplb_core_tick(&c, t + 1.1);
    fplb_core_tick(&c, t + 2.2);
    CHECK(count_of("plan") == 0);

    /* a pilot edit: reported within a second, with the generation bumped */
    strcat(sim.text[0], "P ELZUS\n");
    strcpy(sim.ids[0][sim.count[0]++], "ELZUS");
    fplb_core_tick(&c, t + 3.3);
    CHECK(last_of("plan", line, sizeof(line)));
    CHECK_HAS(line, "\"reason\":\"edit\"");
    CHECK_HAS(line, "\"gen\":8");
    CHECK_HAS(line, "ELZUS");
    /* and only once */
    clear_out();
    fplb_core_tick(&c, t + 4.4);
    CHECK(count_of("plan") == 0);

    /* the navigator recomputing legs is not a pilot edit (bench flight
     * 2026-12-01: conditional legs moved every second, and the departure
     * airport's altitude in the saved text changed at takeoff) */
    clear_out();
    jitter_deg = 0.0123f;
    jitter_alt = 189;
    fplb_core_tick(&c, t + 4.41);
    {
        char *p = strstr(sim.text[0], "P KSBA");
        CHECK(p != NULL);
        /* an entry-shaped line whose altitude column changes */
        strcat(sim.text[0], "1 KSMX ADES 13.000000 34.9 -120.4\n");
    }
    fplb_core_tick(&c, t + 5.6);
    CHECK(count_of("plan") == 1); /* the added line is a real change */
    clear_out();
    {
        char *p = strstr(sim.text[0], "ADES 13.000000");
        CHECK(p != NULL);
        if (p) memcpy(p, "ADES 20.000000", 14);
    }
    jitter_deg = 0.0456f;
    jitter_alt = 412;
    fplb_core_tick(&c, t + 6.7);
    CHECK(count_of("plan") == 0); /* only the altitude column and coordinates moved */
    jitter_deg = 0.0f;
    jitter_alt = 0;
    fplb_core_tick(&c, t + 7.8);
    CHECK(count_of("plan") == 0);
    t += 4.0; /* keep the later timings past these ticks */

    /* active entry: a change is reported on the next tick */
    sim.dest[0] = 3;
    fplb_core_tick(&c, t + 4.5);
    CHECK(last_of("active", line, sizeof(line)));
    CHECK_HAS(line, "\"dest\":[3,0,0,0]");

    /* set_dest and direct_to, with the index checked */
    clear_out();
    fplb_core_on_line(&c, "{\"op\":\"direct_to\",\"plan\":\"primary\",\"index\":4}", t + 5);
    CHECK(last_of("ack", line, sizeof(line)) && sim.dest[0] == 4);
    fplb_core_on_line(&c, "{\"op\":\"set_dest\",\"plan\":\"approach\",\"index\":5}", t + 5);
    CHECK(last_of("error", line, sizeof(line)));
    CHECK_HAS(line, "\"code\":\"bad_index\"");
    fplb_core_on_line(&c, "{\"op\":\"set_dest\",\"plan\":\"temporary\",\"index\":0}", t + 5);
    CHECK(last_of("error", line, sizeof(line)));
    CHECK_HAS(line, "\"code\":\"bad_message\"");

    /* push then roll back: the plan and the active entry come back */
    t += 10;
    clear_out();
    sim.dest[0] = 2;
    fplb_core_on_line(&c, "{\"op\":\"push\",\"gen\":9,\"plan\":\"P KSBA\\nP NOPE\\n\"}", t);
    fplb_core_tick(&c, t + 4.0);
    CHECK(last_of("pushed", line, sizeof(line)));
    CHECK(sim.count[0] == 2);
    fplb_core_on_line(&c, "{\"op\":\"rollback\",\"gen\":9}", t + 5);
    CHECK(last_of("ack", line, sizeof(line)));
    CHECK_HAS(line, "\"op\":\"rollback\"");
    fplb_core_tick(&c, t + 9.0);
    CHECK(last_of("rolled_back", line, sizeof(line)));
    CHECK_HAS(line, "\"gen\":9");
    CHECK_HAS(line, "ELZUS");
    CHECK(sim.count[0] == 6);
    CHECK(sim.dest[0] == 2);
    /* the rollback is not mistaken for a pilot edit */
    clear_out();
    fplb_core_tick(&c, t + 10.5);
    CHECK(count_of("plan") == 0);

    /* get, hello and garbage */
    clear_out();
    fplb_core_on_line(&c, "{\"op\":\"get\"}", t + 11);
    CHECK(last_of("plan", line, sizeof(line)));
    CHECK_HAS(line, "\"reason\":\"request\"");
    fplb_core_on_line(&c, "{\"op\":\"hello\"}", t + 11);
    CHECK(last_of("hello", line, sizeof(line)));
    CHECK_HAS(line, "Cirrus SR22.acf");
    fplb_core_on_line(&c, "garbage", t + 11);
    CHECK(last_of("error", line, sizeof(line)));
    CHECK_HAS(line, "\"code\":\"bad_message\"");
    fplb_core_on_line(&c, "{\"op\":\"fly\"}", t + 11);
    CHECK(last_of("error", line, sizeof(line)));
    CHECK_HAS(line, "\"code\":\"unknown_op\"");
    fplb_core_on_line(&c, "{\"op\":\"push\",\"plan\":\"P A\\n\"}", t + 11);
    CHECK(last_of("error", line, sizeof(line)));
    CHECK_HAS(line, "push needs an integer gen");

    /* heartbeat once a second, only while connected */
    clear_out();
    fplb_core_tick(&c, t + 13);
    CHECK(count_of("hb") == 1);
    fplb_core_on_disconnect(&c);
    clear_out();
    fplb_core_tick(&c, t + 15);
    CHECK(out_len == 0);
    fplb_core_free(&c);

    /* an X-Plane without the 4.1 API: hello says so, requests are refused */
    {
        fplb_fms none = make_fms(0);
        CHECK(fplb_core_init(&c, &none, f_send, NULL, 4.0));
        clear_out();
        fplb_core_on_connect(&c, &info, 0);
        CHECK(last_of("hello", line, sizeof(line)));
        CHECK_HAS(line, "\"api\":false");
        CHECK(count_of("plan") == 0);
        fplb_core_on_line(&c, "{\"op\":\"push\",\"gen\":1,\"plan\":\"P A\\n\"}", 1);
        CHECK(last_of("error", line, sizeof(line)));
        CHECK_HAS(line, "\"code\":\"no_api\"");
        fplb_core_free(&c);
    }

    /* the steering watchdog (XPSTEER2) */
    {
        fplb_gps gps;
        double w = 1000.0;
        int i;
        gps.ctx = NULL;
        gps.get = g_get;
        gps.clear = g_clear;
        CHECK(fplb_core_init(&c, &fms, f_send, NULL, 4.0));
        fplb_core_set_gps(&c, &gps, 2.0);
        clear_out();
        fplb_core_on_connect(&c, &info, w);
        CHECK(last_of("hello", line, sizeof(line)));
        CHECK_HAS(line, "\"watchdog_ms\":2000");

        /* the gateway steers: heartbeats keep the flag, 10 Hz ticks for 10 s */
        gps_flag = 1;
        gps_clears = 0;
        for (i = 0; i <= 100; i++) {
            if (i % 10 == 0) fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1}", w + i / 10.0);
            fplb_core_tick(&c, w + i / 10.0);
        }
        CHECK(gps_flag == 1 && gps_clears == 0);
        CHECK(count_of("error") == 0); /* hb has no reply */

        /* the gateway goes silent: kept for 2 s, cleared after, logged once */
        w += 10.0;
        fplb_core_tick(&c, w + 1.9);
        CHECK(gps_flag == 1 && gps_clears == 0);
        fplb_core_tick(&c, w + 2.1);
        CHECK(gps_flag == 0 && gps_clears == 1);
        CHECK_HAS(gps_why, "no line from fix-gateway for 2.1 s");
        fplb_core_tick(&c, w + 5.0);
        CHECK(gps_clears == 1);
        /* the plugin never sets the flag: something else setting it again stays */
        gps_flag = 1;
        fplb_core_tick(&c, w + 6.0);
        CHECK(gps_flag == 1 && gps_clears == 1);

        /* any line counts, not just hb: a push stream keeps it */
        w += 10.0;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1}", w);
        fplb_core_on_line(&c, "{\"op\":\"get\"}", w + 1.5);
        fplb_core_tick(&c, w + 3.0);
        CHECK(gps_flag == 1 && gps_clears == 1);
        fplb_core_tick(&c, w + 3.6);
        CHECK(gps_flag == 0 && gps_clears == 2);

        /* steer 0: the gateway gave the needle back itself; silence after is not ours */
        w += 10.0;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1}", w);
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0}", w + 1.0);
        gps_flag = 1; /* another add-on's */
        fplb_core_tick(&c, w + 5.0);
        CHECK(gps_flag == 1 && gps_clears == 2);

        /* no hb ever (an older gateway): a quiet link never clears */
        fplb_core_on_disconnect(&c);
        CHECK(gps_clears == 2);
        fplb_core_on_connect(&c, &info, w + 6.0);
        fplb_core_tick(&c, w + 30.0);
        CHECK(gps_flag == 1 && gps_clears == 2);

        /* the link drops while steering: cleared at once */
        w += 40.0;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1}", w);
        fplb_core_on_disconnect(&c);
        CHECK(gps_flag == 0 && gps_clears == 3);
        CHECK_HAS(gps_why, "disconnected");

        /* a flag that already reads 0 is not written */
        fplb_core_on_connect(&c, &info, w + 1.0);
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1}", w + 1.0);
        fplb_core_tick(&c, w + 4.0);
        CHECK(gps_clears == 3);
        fplb_core_free(&c);
    }

    /* the flight director watchdog (ATTWDOG1) */
    {
        fplb_gps gps;
        fplb_override fd;
        double w = 1000.0;
        int i;
        gps.ctx = fd.ctx = NULL;
        gps.get = g_get;
        gps.clear = g_clear;
        fd.get = d_get;
        fd.clear = d_clear;
        CHECK(fplb_core_init(&c, &fms, f_send, NULL, 4.0));
        fplb_core_set_gps(&c, &gps, 2.0);
        fplb_core_set_fd(&c, &fd, 2.0);
        clear_out();
        fplb_core_on_connect(&c, &info, w);
        CHECK(last_of("hello", line, sizeof(line)));
        CHECK_HAS(line, "\"watchdog_ms\":2000");
        CHECK_HAS(line, "\"watchdog_fd\":1");

        /* xplane_inner is engaged: heartbeats keep it, 10 Hz ticks for 10 s */
        gps_flag = 0;
        gps_clears = 0;
        fd_flag = 1;
        fd_clears = 0;
        for (i = 0; i <= 100; i++) {
            if (i % 10 == 0) fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0,\"fd\":1}", w + i / 10.0);
            fplb_core_tick(&c, w + i / 10.0);
        }
        CHECK(fd_flag == 1 && fd_clears == 0);
        CHECK(count_of("error") == 0);

        /* the gateway goes silent: kept for 2 s, let go after, once */
        w += 10.0;
        fplb_core_tick(&c, w + 1.9);
        CHECK(fd_flag == 1 && fd_clears == 0);
        fplb_core_tick(&c, w + 2.1);
        CHECK(fd_flag == 0 && fd_clears == 1);
        CHECK_HAS(fd_why, "no line from fix-gateway for 2.1 s");
        CHECK(gps_clears == 0); /* the gateway did not steer the needle */
        fplb_core_tick(&c, w + 5.0);
        CHECK(fd_clears == 1);
        /* never set by the plugin: a pilot or add-on setting it again stays */
        fd_flag = 1;
        fplb_core_tick(&c, w + 6.0);
        CHECK(fd_flag == 1 && fd_clears == 1);

        /* both held: one silence lets go of both */
        w += 10.0;
        gps_flag = 1;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1,\"fd\":1}", w);
        fplb_core_tick(&c, w + 2.1);
        CHECK(fd_flag == 0 && fd_clears == 2);
        CHECK(gps_flag == 0 && gps_clears == 1);

        /* fd 0: xplane_inner let go itself; silence after is not ours */
        w += 10.0;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0,\"fd\":1}", w);
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0,\"fd\":0}", w + 1.0);
        fd_flag = 1; /* the pilot's own, or another add-on's */
        fplb_core_tick(&c, w + 5.0);
        CHECK(fd_flag == 1 && fd_clears == 2);

        /* an hb with no fd (a gateway before ATTWDOG1) holds nothing */
        w += 10.0;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0}", w);
        fplb_core_tick(&c, w + 5.0);
        CHECK(fd_flag == 1 && fd_clears == 2);

        /* the link drops while engaged: let go at once */
        w += 10.0;
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0,\"fd\":1}", w);
        fplb_core_on_disconnect(&c);
        CHECK(fd_flag == 0 && fd_clears == 3);
        CHECK_HAS(fd_why, "disconnected");

        /* already let go (the gateway released it before dying): nothing is pressed */
        fplb_core_on_connect(&c, &info, w + 1.0);
        fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":0,\"fd\":1}", w + 1.0);
        fplb_core_tick(&c, w + 4.0);
        CHECK(fd_clears == 3);
        fplb_core_free(&c);
    }

    /* no flight director watchdog: hello does not say it has one */
    {
        fplb_gps gps;
        gps.ctx = NULL;
        gps.get = g_get;
        gps.clear = g_clear;
        CHECK(fplb_core_init(&c, &fms, f_send, NULL, 4.0));
        fplb_core_set_gps(&c, &gps, 2.0);
        clear_out();
        fplb_core_on_connect(&c, &info, 0);
        CHECK(last_of("hello", line, sizeof(line)));
        CHECK_HAS(line, "\"watchdog_ms\":2000");
        CHECK(strstr(line, "watchdog_fd") == NULL);
        fplb_core_free(&c);
    }

    /* no watchdog set (no override_gps dataref): hello does not offer one */
    CHECK(fplb_core_init(&c, &fms, f_send, NULL, 4.0));
    clear_out();
    fplb_core_on_connect(&c, &info, 0);
    CHECK(last_of("hello", line, sizeof(line)));
    CHECK(strstr(line, "watchdog_ms") == NULL);
    fplb_core_on_line(&c, "{\"op\":\"hb\",\"steer\":1}", 0);
    fplb_core_on_disconnect(&c);
    fplb_core_free(&c);

    CHECK_DONE("test_core");
}
