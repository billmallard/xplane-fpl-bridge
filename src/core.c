/* SPDX-License-Identifier: Apache-2.0 */
#define _CRT_SECURE_NO_WARNINGS
#include "core.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "json.h"

#define EDIT_PERIOD_S 1.0
#define HB_PERIOD_S 1.0

static const char *fpl_name(int base) { return base == FPLB_FPL_APPROACH ? "approach" : "primary"; }

static void emit(fplb_core *c, jbuf *b)
{
    jb_rawn(b, "\n", 1);
    if (!b->err && c->connected) c->send(c->send_ctx, b->p, b->len);
}

static void send_error(fplb_core *c, const char *op, long long gen, int has_gen, const char *code,
                       const char *msg)
{
    jbuf b;
    jb_init(&b);
    jb_raw(&b, "{\"type\":\"error\"");
    if (op) { jb_key(&b, "op", 0); jb_str(&b, op); }
    if (has_gen) { jb_key(&b, "gen", 0); jb_int(&b, gen); }
    jb_key(&b, "code", 0); jb_str(&b, code);
    jb_key(&b, "msg", 0); jb_str(&b, msg);
    jb_raw(&b, "}");
    emit(c, &b);
    jb_free(&b);
}

static void send_ack(fplb_core *c, const char *op, long long gen, int has_gen)
{
    jbuf b;
    jb_init(&b);
    jb_raw(&b, "{\"type\":\"ack\"");
    jb_key(&b, "op", 0); jb_str(&b, op);
    if (has_gen) { jb_key(&b, "gen", 0); jb_int(&b, gen); }
    jb_raw(&b, "}");
    emit(c, &b);
    jb_free(&b);
}

/* Save device's plan into c->scratch. Returns its length, or -1 if it did
 * not fit (then the scratch holds a truncated, NUL-terminated prefix). */
static long save_plan(fplb_core *c, int device)
{
    unsigned need = c->fms.save(c->fms.ctx, device, c->scratch, FPLB_PLAN_MAX + 1);
    if (need == 0) { c->scratch[0] = 0; return 0; }
    if (need > FPLB_PLAN_MAX + 1) { c->scratch[FPLB_PLAN_MAX] = 0; return -1; }
    c->scratch[need - 1] = 0;
    return (long)(need - 1);
}

static void put_entries(fplb_core *c, jbuf *b, int fpl)
{
    int i, n = c->fms.count(c->fms.ctx, fpl);
    jb_raw(b, "[");
    for (i = 0; i < n; i++) {
        fplb_entry e;
        memset(&e, 0, sizeof(e));
        c->fms.entry(c->fms.ctx, fpl, i, &e);
        e.id[sizeof(e.id) - 1] = 0;
        if (i) jb_raw(b, ",");
        jb_raw(b, "{\"type\":"); jb_int(b, e.type);
        jb_raw(b, ",\"id\":"); jb_str(b, e.id);
        jb_raw(b, ",\"alt\":"); jb_int(b, e.alt);
        jb_raw(b, ",\"lat\":"); jb_num(b, e.lat, 6);
        jb_raw(b, ",\"lon\":"); jb_num(b, e.lon, 6);
        jb_raw(b, "}");
    }
    jb_raw(b, "]");
}

/* The body every plan-carrying message shares: device, plan text, entries,
 * destination indices. */
static void put_plan_body(fplb_core *c, jbuf *b, int device)
{
    long len = save_plan(c, device);
    jb_key(b, "device", 0); jb_int(b, device);
    jb_key(b, "plan", 0);
    jb_strn(b, c->scratch, len < 0 ? strlen(c->scratch) : (size_t)len);
    if (len < 0) { jb_key(b, "truncated", 0); jb_raw(b, "true"); }
    jb_key(b, "entries", 0);
    jb_raw(b, "{\"primary\":");
    put_entries(c, b, FPLB_FPL_PRIMARY + device);
    jb_raw(b, ",\"approach\":");
    put_entries(c, b, FPLB_FPL_APPROACH + device);
    jb_raw(b, "}");
    jb_key(b, "dest", 0);
    jb_raw(b, "{\"primary\":");
    jb_int(b, c->fms.get_dest(c->fms.ctx, FPLB_FPL_PRIMARY + device));
    jb_raw(b, ",\"approach\":");
    jb_int(b, c->fms.get_dest(c->fms.ctx, FPLB_FPL_APPROACH + device));
    jb_raw(b, "}");
}

static void send_plan_msg(fplb_core *c, const char *type, const char *reason, long long gen,
                          int device)
{
    jbuf b;
    jb_init(&b);
    jb_raw(&b, "{\"type\":"); jb_str(&b, type);
    jb_key(&b, "gen", 0); jb_int(&b, gen);
    if (reason) { jb_key(&b, "reason", 0); jb_str(&b, reason); }
    put_plan_body(c, &b, device);
    jb_raw(&b, "}");
    emit(c, &b);
    jb_free(&b);
}

/* ---- edit detection --------------------------------------------------- */

static unsigned long long fnv(unsigned long long h, const void *p, size_t n)
{
    const unsigned char *s = (const unsigned char *)p;
    size_t i;
    for (i = 0; i < n; i++) {
        h ^= s[i];
        h *= 1099511628211ULL;
    }
    return h;
}

/* Hash the saved text with the altitude column of each entry line left out.
 * An entry line is "<type> <ident> <via> <alt> <lat> <lon>"; header lines
 * (I, 1100 Version, CYCLE, ADEP, SID, ...) are hashed whole. The navigator
 * rewrites an entry's altitude by itself (the departure airport's became the
 * takeoff altitude on the bench), so the column is not evidence of an edit. */
static unsigned long long hash_text(unsigned long long h, const char *s)
{
    while (*s) {
        const char *eol = strchr(s, '\n');
        size_t n = eol ? (size_t)(eol - s) : strlen(s);
        const char *p = s, *e = s + n;
        int field = 0, entry = (*s >= '0' && *s <= '9');
        while (p < e) {
            const char *q;
            while (p < e && (*p == ' ' || *p == '\t' || *p == '\r')) p++;
            q = p;
            while (q < e && *q != ' ' && *q != '\t' && *q != '\r') q++;
            if (q > p && !(entry && field == 3)) {
                h = fnv(h, p, (size_t)(q - p));
                h = fnv(h, " ", 1);
            }
            if (q > p) field++;
            p = q;
        }
        h = fnv(h, "\n", 1);
        s = eol ? eol + 1 : e;
    }
    return h;
}

/* Hash of what a pilot edit changes on the pilot-side unit: the saved plan text
 * (less entry altitudes) and the type and ident of every primary and approach
 * entry. Coordinates and altitudes are left out. The navigator recomputes them
 * for conditional legs ("(413)", "(INTC)") every second while it flies them,
 * which the 2026-12-01 bench flight reported as an edit a second. The navaid
 * reference fills in asynchronously, so it is left out too. */
static unsigned long long plan_hash(fplb_core *c)
{
    unsigned long long h = 14695981039346656037ULL;
    int k;
    save_plan(c, 0);
    h = hash_text(h, c->scratch);
    for (k = 0; k < 2; k++) {
        int fpl = k ? FPLB_FPL_APPROACH : FPLB_FPL_PRIMARY;
        int i, n = c->fms.count(c->fms.ctx, fpl);
        h = fnv(h, &n, sizeof(n));
        for (i = 0; i < n; i++) {
            fplb_entry e;
            char row[300];
            int rl;
            memset(&e, 0, sizeof(e));
            c->fms.entry(c->fms.ctx, fpl, i, &e);
            e.id[sizeof(e.id) - 1] = 0;
            rl = snprintf(row, sizeof(row), "%d|%s;", e.type, e.id);
            h = fnv(h, row, rl > 0 ? (size_t)rl : 0);
        }
    }
    return h;
}

static void rebase(fplb_core *c, double now)
{
    c->base_hash = plan_hash(c);
    c->base_valid = 1;
    c->next_edit_check = now + EDIT_PERIOD_S;
}

static void check_edit(fplb_core *c, double now)
{
    unsigned long long h;
    if (now < c->next_edit_check) return;
    c->next_edit_check = now + EDIT_PERIOD_S;
    h = plan_hash(c);
    if (!c->base_valid) {
        c->base_hash = h;
        c->base_valid = 1;
        return;
    }
    if (h == c->base_hash) return;
    /* neither the last plan nor the one a push produced: the pilot edited it */
    c->base_hash = h;
    c->gen++;
    send_plan_msg(c, "plan", "edit", c->gen, 0);
}

/* ---- active entry ----------------------------------------------------- */

static void send_active(fplb_core *c)
{
    jbuf b;
    int i;
    jb_init(&b);
    jb_raw(&b, "{\"type\":\"active\",\"dest\":[");
    for (i = 0; i < FPLB_N_FPL; i++) { if (i) jb_raw(&b, ","); jb_int(&b, c->last_dest[i]); }
    jb_raw(&b, "],\"count\":[");
    for (i = 0; i < FPLB_N_FPL; i++) { if (i) jb_raw(&b, ","); jb_int(&b, c->last_count[i]); }
    jb_raw(&b, "]}");
    emit(c, &b);
    jb_free(&b);
}

static void check_active(fplb_core *c, int force)
{
    int i, changed = !c->active_valid;
    for (i = 0; i < FPLB_N_FPL; i++) {
        int d = c->fms.get_dest(c->fms.ctx, i);
        int n = c->fms.count(c->fms.ctx, i);
        if (d != c->last_dest[i] || n != c->last_count[i]) changed = 1;
        c->last_dest[i] = d;
        c->last_count[i] = n;
    }
    c->active_valid = 1;
    if (changed || force) send_active(c);
}

/* ---- lifecycle -------------------------------------------------------- */

int fplb_core_init(fplb_core *c, const fplb_fms *fms, fplb_send_fn send, void *send_ctx,
                   double settle_s)
{
    memset(c, 0, sizeof(*c));
    c->fms = *fms;
    c->send = send;
    c->send_ctx = send_ctx;
    c->settle_s = settle_s;
    c->scratch = (char *)malloc(FPLB_PLAN_MAX + 1);
    c->rb_text = (char *)malloc(FPLB_PLAN_MAX + 1);
    if (!c->scratch || !c->rb_text) {
        fplb_core_free(c);
        return 0;
    }
    return 1;
}

void fplb_core_free(fplb_core *c)
{
    free(c->scratch);
    free(c->rb_text);
    c->scratch = c->rb_text = NULL;
}

static void send_hello(fplb_core *c)
{
    const fplb_sim_info *info = &c->info;
    jbuf b;
    jb_init(&b);
    jb_raw(&b, "{\"type\":\"hello\"");
    jb_key(&b, "proto", 0); jb_int(&b, FPLB_PROTO);
    jb_key(&b, "plugin", 0); jb_str(&b, FPLB_VERSION);
    jb_key(&b, "xplane", 0); jb_int(&b, info->xplane);
    jb_key(&b, "xplm", 0); jb_int(&b, info->xplm);
    jb_key(&b, "aircraft", 0); jb_str(&b, info->aircraft);
    jb_key(&b, "api", 0); jb_raw(&b, c->fms.api ? "true" : "false");
    if (c->fms.api) {
        /* What device 0 answers with. A GPS has primary and approach plans and an
         * FMS active and temporary; a third-party navigator answers nothing.
         * Telling those apart from an empty plan is FPLX2's to measure. */
        long len = save_plan(c, 0);
        jb_key(&b, "device0", 0);
        jb_raw(&b, "{\"save_len\":"); jb_int(&b, len);
        jb_raw(&b, ",\"count\":[");
        {
            int i;
            for (i = 0; i < FPLB_N_FPL; i++) {
                if (i) jb_raw(&b, ",");
                jb_int(&b, c->fms.count(c->fms.ctx, i));
            }
        }
        jb_raw(&b, "]}");
    }
    jb_key(&b, "settle_ms", 0); jb_int(&b, (long long)(c->settle_s * 1000.0 + 0.5));
    if (c->gps.clear || c->fd.clear) {
        /* fix-gateway sends its heartbeat only to a plugin that watches it */
        jb_key(&b, "watchdog_ms", 0); jb_int(&b, (long long)(c->watchdog_s * 1000.0 + 0.5));
    }
    /* and knows a dead gateway leaves the flight director set without this */
    if (c->fd.clear) { jb_key(&b, "watchdog_fd", 0); jb_int(&b, 1); }
    jb_raw(&b, "}");
    emit(c, &b);
    jb_free(&b);
}

void fplb_core_set_gps(fplb_core *c, const fplb_gps *gps, double watchdog_s)
{
    c->gps = *gps;
    c->watchdog_s = watchdog_s;
}

void fplb_core_set_fd(fplb_core *c, const fplb_override *fd, double watchdog_s)
{
    c->fd = *fd;
    c->watchdog_s = watchdog_s;
}

/* Once per loss; the next hb that says the gateway holds it arms it again. */
static void release(const fplb_override *o, int *held, const char *why)
{
    if (!*held) return;
    *held = 0;
    if (!o->clear) return;
    if (o->get && !o->get(o->ctx)) return; /* the gateway let go itself */
    o->clear(o->ctx, why);
}

/* The gateway that set them is gone: X-Plane's navigator gets its needle back
 * (XPSTEER2), and the pilot the airplane (ATTWDOG1). */
static void release_all(fplb_core *c, const char *why)
{
    release(&c->gps, &c->gw_steers, why);
    release(&c->fd, &c->gw_fd, why);
}

void fplb_core_on_connect(fplb_core *c, const fplb_sim_info *info, double now)
{
    c->connected = 1;
    c->last_rx = now;
    if (info) c->info = *info;
    c->info.aircraft[sizeof(c->info.aircraft) - 1] = 0;
    c->next_hb = now + HB_PERIOD_S;
    send_hello(c);
    if (!c->fms.api) return;
    /* a snapshot, so the bridge starts from what the sim holds now */
    if (c->pending == FPLB_IDLE) {
        rebase(c, now);
        send_plan_msg(c, "plan", "connect", c->gen, 0);
    }
    check_active(c, 1);
}

void fplb_core_on_disconnect(fplb_core *c)
{
    c->connected = 0;
    release_all(c, "fix-gateway disconnected");
}

/* ---- requests --------------------------------------------------------- */

static int plan_id(const char *line, int device, int *out)
{
    char name[32];
    int r = json_get_str(line, "plan", name, sizeof(name), NULL);
    if (r <= 0) return 0;
    if (strcmp(name, "primary") == 0) *out = FPLB_FPL_PRIMARY + device;
    else if (strcmp(name, "approach") == 0) *out = FPLB_FPL_APPROACH + device;
    else return 0;
    return 1;
}

static int get_device(const char *line, int *device)
{
    long long d = 0;
    int r = json_get_int(line, "device", &d);
    if (r < 0 || d < 0 || d > 1) return 0;
    *device = (int)d;
    return 1;
}

static void do_push(fplb_core *c, const char *line, long long gen, int has_gen, double now)
{
    size_t len = 0;
    int st, device = 0, i;
    char *text;
    long cur;
    if (!has_gen) { send_error(c, "push", 0, 0, "bad_message", "push needs an integer gen"); return; }
    if (!get_device(line, &device)) { send_error(c, "push", gen, 1, "bad_message", "device must be 0 or 1"); return; }
    if (c->pending != FPLB_IDLE) { send_error(c, "push", gen, 1, "busy", "a push or rollback is settling"); return; }
    text = json_get_str_alloc(line, "plan", &len, &st);
    if (st <= 0) { send_error(c, "push", gen, 1, "bad_message", "push needs the .fms text in plan"); return; }
    if (len > FPLB_PLAN_MAX) {
        free(text);
        send_error(c, "push", gen, 1, "too_big", "plan text over 64 KB");
        return;
    }
    /* the rollback copy: the plan and the active entries before this push */
    cur = save_plan(c, device);
    if (cur < 0) {
        free(text);
        send_error(c, "push", gen, 1, "too_big", "the current plan does not fit the rollback copy");
        return;
    }
    memcpy(c->rb_text, c->scratch, (size_t)cur + 1);
    c->rb_len = (unsigned)cur;
    c->rb_device = device;
    for (i = 0; i < FPLB_N_FPL; i++) c->rb_dest[i] = c->fms.get_dest(c->fms.ctx, i);
    c->rb_valid = 1;

    c->fms.load(c->fms.ctx, device, text, (unsigned)len);
    free(text);
    c->pending = FPLB_PUSHING;
    c->pending_gen = gen;
    c->pending_device = device;
    c->pending_due = now + c->settle_s;
    send_ack(c, "push", gen, 1);
}

static void do_rollback(fplb_core *c, long long gen, int has_gen, double now)
{
    if (c->pending != FPLB_IDLE) { send_error(c, "rollback", gen, has_gen, "busy", "a push or rollback is settling"); return; }
    if (!c->rb_valid) { send_error(c, "rollback", gen, has_gen, "no_rollback", "no push to roll back"); return; }
    c->fms.load(c->fms.ctx, c->rb_device, c->rb_text, c->rb_len);
    c->pending = FPLB_ROLLING_BACK;
    c->pending_gen = has_gen ? gen : c->gen;
    c->pending_device = c->rb_device;
    c->pending_due = now + c->settle_s;
    send_ack(c, "rollback", c->pending_gen, 1);
}

static void do_set(fplb_core *c, const char *line, const char *op, int direct)
{
    int device = 0, fpl, n;
    long long index;
    if (!get_device(line, &device) || !plan_id(line, device, &fpl)) {
        send_error(c, op, 0, 0, "bad_message", "needs plan (primary or approach) and device 0 or 1");
        return;
    }
    if (json_get_int(line, "index", &index) != 1) {
        send_error(c, op, 0, 0, "bad_message", "needs an integer index");
        return;
    }
    n = c->fms.count(c->fms.ctx, fpl);
    if (index < 0 || index >= n) {
        char msg[96];
        snprintf(msg, sizeof(msg), "index %lld outside the %s plan's %d entries", index, fpl_name(fpl - device), n);
        send_error(c, op, 0, 0, "bad_index", msg);
        return;
    }
    if (direct) c->fms.direct_to(c->fms.ctx, fpl, (int)index);
    else c->fms.set_dest(c->fms.ctx, fpl, (int)index);
    send_ack(c, op, 0, 0);
}

void fplb_core_on_line(fplb_core *c, const char *line, double now)
{
    char op[32];
    long long gen = 0;
    int has_gen, r;
    c->last_rx = now;
    r = json_get_str(line, "op", op, sizeof(op), NULL);
    if (r <= 0) { send_error(c, NULL, 0, 0, "bad_message", "not a JSON object with a string op"); return; }
    r = json_get_int(line, "gen", &gen);
    if (r < 0) { send_error(c, op, 0, 0, "bad_message", "gen must be an integer"); return; }
    has_gen = r == 1;

    if (strcmp(op, "hello") == 0) { send_hello(c); return; }
    if (strcmp(op, "hb") == 0) {
        /* no reply: the plugin sends its own heartbeat */
        long long steer = 0, fd = 0;
        c->gw_steers = json_get_int(line, "steer", &steer) == 1 && steer != 0;
        c->gw_fd = json_get_int(line, "fd", &fd) == 1 && fd != 0;
        return;
    }
    if (!c->fms.api) {
        send_error(c, op, gen, has_gen, "no_api", "this X-Plane has no flight plan API (12.1 or later needed)");
        return;
    }
    if (strcmp(op, "push") == 0) do_push(c, line, gen, has_gen, now);
    else if (strcmp(op, "rollback") == 0) do_rollback(c, gen, has_gen, now);
    else if (strcmp(op, "set_dest") == 0) do_set(c, line, op, 0);
    else if (strcmp(op, "direct_to") == 0) do_set(c, line, op, 1);
    else if (strcmp(op, "get") == 0) {
        int device = 0;
        if (!get_device(line, &device)) { send_error(c, op, 0, 0, "bad_message", "device must be 0 or 1"); return; }
        send_plan_msg(c, "plan", "request", c->gen, device);
    } else send_error(c, op, gen, has_gen, "unknown_op", "unknown op");
}

/* ---- clock ------------------------------------------------------------ */

static void finish_pending(fplb_core *c, double now)
{
    int i;
    if (c->pending == FPLB_ROLLING_BACK) {
        /* restore where each plan was flying to, now the reload has settled */
        for (i = 0; i < FPLB_N_FPL; i++) {
            int n = c->fms.count(c->fms.ctx, i);
            if (c->rb_dest[i] >= 0 && c->rb_dest[i] < n) c->fms.set_dest(c->fms.ctx, i, c->rb_dest[i]);
        }
    }
    if (c->pending_gen > c->gen) c->gen = c->pending_gen;
    send_plan_msg(c, c->pending == FPLB_PUSHING ? "pushed" : "rolled_back", NULL, c->pending_gen,
                  c->pending_device);
    c->pending = FPLB_IDLE;
    /* what the push produced is the expected plan, not a pilot edit */
    rebase(c, now);
}

void fplb_core_tick(fplb_core *c, double now)
{
    if (c->connected && (c->gw_steers || c->gw_fd) && now - c->last_rx > c->watchdog_s) {
        char why[64];
        snprintf(why, sizeof(why), "no line from fix-gateway for %.1f s", now - c->last_rx);
        release_all(c, why);
    }
    if (c->fms.api) {
        if (c->pending != FPLB_IDLE) {
            if (now >= c->pending_due) finish_pending(c, now);
        } else {
            check_edit(c, now);
        }
        if (c->connected) check_active(c, 0);
    }
    if (c->connected && now >= c->next_hb) {
        jbuf b;
        c->next_hb = now + HB_PERIOD_S;
        jb_init(&b);
        jb_raw(&b, "{\"type\":\"hb\",\"seq\":");
        jb_int(&b, ++c->hb_seq);
        jb_raw(&b, "}");
        emit(c, &b);
        jb_free(&b);
    }
}
