/* diag.c: Diagnostics, a dealer-style scan tool on the head unit. This file is the screens; the engine process (dg_engine.c) talks
 * to the dongle and the car.
 *
 *   jog dial: move; push: open; BACK: one step back; tilt left/right: other column on the start screen, other value in the graph
 *   touch: everything that can be selected; lists scroll under the finger
 *
 * It reads. The one thing it changes in the car is clearing fault codes: parked, ignition on, engine off, asked twice. */
#include <dirent.h>
#include <errno.h>
#include <glob.h>
#include <math.h>
#include <poll.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "dg_engine.h"
#include "dg_io.h"
#include "dg_signals.h"
#include "g80_safety.h"
#include "g80app.h"

#define W G80_APP_W
#define H G80_APP_H
#define TOP 76
#define ROW 104
#define COL_BAD 0xff5a4fffu
#define COL_DIM 0x6d8297ffu
#define MAXROW 200
#define MAXDTC 256
#define NHIST 240

enum { S_HOME, S_DONGLE, S_SEARCH, S_STEPS, S_PIN, S_SAVED, S_SCAN, S_MODULE, S_CODE, S_CONFIRM, S_LIVE, S_PAGE, S_GRAPH, S_TIRES,
       S_READY, S_INFO, S_REPORTS, S_REPORT, S_CHECK, S_SETTINGS, S_ABOUT };
enum { K_NONE, K_BUSY, K_LINKED };

typedef struct { int id, sel, arg; double scroll; } screen;
typedef struct { char t[100], s[160], r[48]; uint32_t col, rcol; int act, arg; } row;
typedef struct { char addr[16], name[64]; } dongle;
typedef struct { int mod; dg_dtc d; } code;
typedef struct { char a[48], b[80]; int ok; } item;

static struct {
    g80_app *a;
    g80_safety safety;
    int fd, timer, us, parked;
    char dir[400];
    char in[8192]; size_t nin;
    screen st[12]; int n;
    row rows[MAXROW]; int nrow;
    /* dongle */
    int link, car, demo, relink, want; char lname[64], laddr[16], volt[16], adapter[48], busy[80];
    dongle saved[6]; int nsaved;
    struct { dongle d; int inq, likely, cod; } dev[30]; int ndev, searching, looked, silent, why;
    struct { int state; char text[80]; } step[6];
    char failtext[240], showcode[12], asktext[160];
    int pininq; dongle pindev; int pin[4], pinpos;
    /* car */
    code dtc[MAXDTC]; int ndtc;
    struct { int state, n; } mod[DG_NMOD];      /* 0 not yet, 1 ok, 2 there but no code reading, 3 silent, 4 error */
    int scanning, scanned, prog, progn; char progtext[60], report[40];
    int clearing, nclrbad;
    double val[DG_NSIG]; int has[DG_NSIG]; int round;
    float hist[NHIST]; int nhist;
    int ready, mil, milcount; item mon[16]; int nmon; int milkm, clrkm, warm; char frz[8]; item frv[8]; int nfrv;
    int info; struct { int mod; char k[32], v[100]; } id[64]; int nid;
    int check, checkstep, checkhold, checkfound; uint64_t checkuntil; char checkfile[40];
    char *view; char *vline[1200]; int nview; char vname[64];
    char *dtctext; char **dtcline; int ndtcline;
    /* touch */
    int px, py, down, drag; double dscroll;
    unsigned tick;
} G;

static screen *top(void) { return &G.st[G.n - 1]; }
static void open_screen(int id, int arg);
static void enter(void);
static void back(void);

__attribute__((format(printf, 1, 2)))
static void send_order(const char *f, ...)
{
    char b[400];
    va_list v;
    va_start(v, f);
    int n = vsnprintf(b, sizeof b - 1, f, v);
    va_end(v);
    if (n <= 0 || G.fd < 0) return;
    if ((size_t)n > sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    if (write(G.fd, b, (size_t)n) != n) g80_log("order not sent: %s", strerror(errno));
}

/* ---------------------------------------------------------------- saved things */
static void save(void)
{
    char p[512], b[2048], q[160];
    size_t n = (size_t)snprintf(b, sizeof b, "{\"us\": %d, \"dongles\": [", G.us);
    for (int i = 0; i < G.nsaved; i++) {
        q[0] = 0;                       /* g80j_quote appends */
        g80j_quote(q, sizeof q, G.saved[i].name);
        n += (size_t)snprintf(b + n, sizeof b - n, "%s{\"addr\": \"%s\", \"name\": %s}", i ? ", " : "", G.saved[i].addr, q);
    }
    n += (size_t)snprintf(b + n, sizeof b - n, "]}\n");
    if (g80_save_path(G.a, "diag.json", p, sizeof p)) g80_write_atomic(p, b, n);
}

static void load(void)
{
    char p[512];
    size_t n;
    G.us = 1;
    char *t = g80_save_path(G.a, "diag.json", p, sizeof p) ? g80_read_file(p, 8192, &n) : NULL;
    if (!t) return;
    g80j *j = g80j_parse(t, n, NULL, 0);
    G.us = (int)g80j_getn(j, "us", 1);
    const g80j *l = g80j_get(j, "dongles");
    for (size_t i = 0; i < g80j_len(l) && G.nsaved < 6; i++) {
        const char *a = g80j_gets(g80j_at(l, i), "addr", "");
        if (strlen(a) != 12 || strspn(a, "0123456789ABCDEF") != 12) continue;
        snprintf(G.saved[G.nsaved].addr, 16, "%s", a);
        snprintf(G.saved[G.nsaved++].name, 64, "%s", g80j_gets(g80j_at(l, i), "name", "Dongle"));
    }
    g80j_free(j);
    free(t);
}

static void remember(const char *addr, const char *name)    /* newest first */
{
    dongle d;
    int i = 0;
    snprintf(d.addr, sizeof d.addr, "%s", addr);
    snprintf(d.name, sizeof d.name, "%s", name);
    while (i < G.nsaved && strcmp(G.saved[i].addr, addr)) i++;
    if (i == G.nsaved && G.nsaved < 6) G.nsaved++;
    if (i > 5) i = 5;
    memmove(&G.saved[1], &G.saved[0], (size_t)i * sizeof d);
    G.saved[0] = d;
    save();
}

static void forget(const char *addr)
{
    int k = 0;
    for (int i = 0; i < G.nsaved; i++) if (strcmp(G.saved[i].addr, addr)) G.saved[k++] = G.saved[i];
    G.nsaved = k;
    save();
}

/* ---------------------------------------------------------------- fault code texts */
static const char *code_text(const char *c)
{
    if (!G.dtctext) {
        char p[512];
        size_t n = 0;
        G.dtctext = g80_data_path(G.a, "dtc.txt", p, sizeof p) ? g80_read_file(p, 1000000, &n) : NULL;
        if (!G.dtctext) return NULL;
        G.dtcline = calloc(12000, sizeof *G.dtcline);
        for (char *s = strtok(G.dtctext, "\n"); s && G.dtcline && G.ndtcline < 12000; s = strtok(NULL, "\n")) G.dtcline[G.ndtcline++] = s;
    }
    int a = 0, b = G.ndtcline - 1;
    while (a <= b) {
        int m = (a + b) / 2, r = strncmp(c, G.dtcline[m], 5);
        if (!r) return G.dtcline[m] + 6;
        if (r < 0) b = m - 1; else a = m + 1;
    }
    return NULL;
}

static void describe(const dg_dtc *d, char *o, size_t max)
{
    const char *t = code_text(d->code), *f = strlen(d->code) == 8 ? dg_failure_type((int)strtol(d->code + 6, NULL, 16)) : NULL;
    if (t && f) snprintf(o, max, "%s: %s", t, f);
    else if (t) snprintf(o, max, "%s", t);
    else snprintf(o, max, "Hyundai/Genesis code, not in the public list%s%s", f ? ": " : "", f ? f : "");
}

static const char *state_text(int f, int proto)
{
    if (f & DG_F_NOW) return "Active now";
    if (f & DG_F_PERMANENT && !(f & DG_F_STORED)) return "Permanent";
    if (f & DG_F_PENDING && !(f & DG_F_STORED)) return "Seen once";
    if (f & DG_F_LAMP) return "Stored, lamp on";
    return f & DG_F_STORED ? "Stored" : proto == DG_DTC_UDS ? "History" : "Stored";
}

/* ---------------------------------------------------------------- reports */
static void write_report(void)
{
    char p[512], name[40], b[260], *o = malloc(60000);
    size_t n = 0, max = 60000;
    time_t t = time(NULL);
    struct tm tm;
    if (!o) return;
    G.report[0] = 0;
    for (int i = 1; i < 1000; i++) {
        snprintf(name, sizeof name, "report_%03d.txt", i);
        if (!g80_save_path(G.a, name, p, sizeof p) || access(p, F_OK) != 0) break;
    }
    localtime_r(&t, &tm);
    strftime(b, sizeof b, "%Y-%m-%d %H:%M", &tm);
#define ADD(...) do { n += (size_t)snprintf(o + n, max - n, __VA_ARGS__); if (n > max - 400) n = max - 400; } while (0)
    ADD("DIAGNOSTIC REPORT%s\nCar clock: %s\nDongle: %s, %s V\n", G.demo ? " (DEMO CAR, not a real one)" : "", b, G.adapter, G.volt);
    for (int i = 0; i < G.nid; i++) if (G.id[i].mod < 0) ADD("%s: %s\n", G.id[i].k, G.id[i].v);
    ADD("\nFault codes: %d\n", G.ndtc);
    for (int m = 0; m < DG_NMOD; m++) {
        if (!G.mod[m].state || G.mod[m].state == 3) continue;
        ADD("\n%s (%s):%s\n", DG_MODULES[m].name, DG_MODULES[m].what, G.mod[m].n ? "" : G.mod[m].state == 1 ? " no codes" : " codes cannot be read");
        for (int i = 0; i < G.ndtc; i++) if (G.dtc[i].mod == m) { describe(&G.dtc[i].d, b, sizeof b); ADD("  %s  %s\n      %s (status %02X)\n", G.dtc[i].d.code, state_text(G.dtc[i].d.flags, G.dtc[i].d.proto), b, (unsigned)G.dtc[i].d.status); }
    }
    ADD("\nNo answer from:");
    for (int m = 0, k = 0; m < DG_NMOD; m++) if (G.mod[m].state == 3) ADD("%s %s", k++ ? "," : "", DG_MODULES[m].name);
    ADD("\n");
#undef ADD
    if (g80_write_atomic(p, o, n) == 0) snprintf(G.report, sizeof G.report, "%s", name);
    free(o);
}

static void view_file(const char *name)
{
    char p[512];
    size_t n = 0;
    free(G.view);
    G.nview = 0;
    G.view = g80_save_path(G.a, name, p, sizeof p) ? g80_read_file(p, 600000, &n) : NULL;
    snprintf(G.vname, sizeof G.vname, "%s", name);
    for (char *s = G.view; s && *s && G.nview < 1200;) {
        char *e = strchr(s, '\n');
        if (e) *e = 0;
        G.vline[G.nview++] = s;
        if (!e) break;
        s = e + 1;
    }
}

/* ---------------------------------------------------------------- orders to the engine */
static int needs_link(int id) { return id == S_SCAN || id == S_LIVE || id == S_PAGE || id == S_GRAPH || id == S_TIRES || id == S_READY || id == S_INFO || id == S_CHECK || id == S_MODULE; }

static void steps_begin(void)
{
    memset(G.step, 0, sizeof G.step);
    G.failtext[0] = G.showcode[0] = G.asktext[0] = 0;
    G.link = K_BUSY;
    G.demo = 0;
}

static void connect_saved(int i)
{
    steps_begin();
    snprintf(G.lname, sizeof G.lname, "%s", G.saved[i].name);
    open_screen(S_STEPS, 0);
    send_order("connect\t%s\t%s", G.saved[i].addr, G.saved[i].name);
}

static void go(int id, int arg)     /* open a screen that needs the car: first the dongle, then the screen */
{
    if (G.link == K_LINKED || !needs_link(id)) { open_screen(id, arg); return; }
    G.want = id * 1000 + arg + 1;
    if (G.nsaved) connect_saved(0);
    else open_screen(S_DONGLE, 0);
}

static void start_scan(int only)
{
    if (only < 0) { G.ndtc = 0; memset(G.mod, 0, sizeof G.mod); G.report[0] = 0; send_order("scan"); }
    else {
        int k = 0;
        for (int i = 0; i < G.ndtc; i++) if (G.dtc[i].mod != only) G.dtc[k++] = G.dtc[i];
        G.ndtc = k;
        send_order("scan\t%d", only);
    }
    G.scanning = 1;
    G.scanned = 0;
}

static void check_try(void) { G.check = 1; G.checkstep = G.checkhold = 0; send_order("check"); }

static void enter(void)     /* the screen on top begins (or comes back): what the engine has to do for it */
{
    screen *s = top();
    static const char *const T[] = { "Start", "Dongle", "Search", "Connecting", "PIN", "Dongle", "Health scan", "Module", "Fault code", "Clear codes?", "Live data", "Live data", "Graph", "Tires", "Emissions check", "Vehicle", "Reports", "Report", "Car check", "Settings", "About" };
    g80_set_title(G.a, T[s->id]);
    if (G.link == K_LINKED) {
        if (s->id == S_PAGE) { send_order("live\t%d", s->arg); }
        else if (s->id == S_TIRES) send_order("live\t8");
        else if (s->id == S_GRAPH) { G.nhist = 0; send_order("one\t%d", s->arg); }
        else if (s->id == S_READY && !G.ready) { G.nmon = G.nfrv = 0; G.milkm = G.clrkm = G.warm = -1; G.frz[0] = 0; G.ready = 1; send_order("ready"); }
        else if (s->id == S_INFO && !G.info) { G.nid = 0; G.info = 1; send_order("info"); }
        else if (s->id == S_SCAN && !G.scanned && !G.scanning) start_scan(-1);
        else if (s->id == S_CHECK && !G.check) { G.checkuntil = dg_now() + 120000; check_try(); }
    }
    g80_redraw(G.a);
}

static void open_screen(int id, int arg)
{
    if (G.n >= 12) G.n = 11;
    screen *s = &G.st[G.n++];
    memset(s, 0, sizeof *s);
    s->id = id;
    s->arg = arg;
    if (id == S_PAGE || id == S_TIRES) memset(G.has, 0, sizeof G.has);
    enter();
}

static void back(void)
{
    screen *s = top();
    if (G.n == 1) { g80_back_unhandled(G.a); return; }
    int id = s->id;
    G.n--;
    if (id == S_SEARCH || id == S_PIN) { send_order("release"); G.link = K_NONE; G.searching = 0; }
    if (id == S_STEPS && G.link != K_LINKED) { send_order("release"); G.link = K_NONE; G.want = 0; }
    if (id == S_PAGE || id == S_TIRES || id == S_GRAPH) send_order("stop");
    if (id == S_SCAN && G.scanning) { send_order("stop"); G.scanning = 0; }
    if (id == S_READY) { if (G.ready == 1) send_order("stop"); G.ready = 0; }
    if (id == S_INFO) { if (G.info == 1) send_order("stop"); G.info = 0; }
    if (id == S_CHECK) { if (G.check == 1) send_order("stop"); G.check = 0; }
    if (id == S_DONGLE) G.want = 0;
    enter();
}

static void close_steps(void)       /* connected: away with the dongle screens, on to what was asked for */
{
    while (G.n > 1 && (top()->id == S_STEPS || top()->id == S_PIN || top()->id == S_SEARCH || top()->id == S_DONGLE || top()->id == S_SAVED)) G.n--;
    int w = G.want;
    G.want = 0;
    if (w) open_screen((w - 1) / 1000, (w - 1) % 1000);
    else enter();
}

static void steps_over(g80_app *a, void *ud) { (void)a; (void)ud; if (top()->id == S_STEPS && G.link == K_LINKED) close_steps(); }

/* ---------------------------------------------------------------- results from the engine */
static void on_event(char *l)
{
    if (!strncmp(l, "bt\t", 3)) {           /* the engine speaks to the launcher */
        if (g80_bt_there(G.a)) g80_bt(G.a, l + 3);
        else if (!strcmp(l + 3, "on")) send_order("bt\tno launcher");
        return;
    }
    char *f[8] = { l, "", "", "", "", "", "", "" };
    int n = 1;
    for (char *p = l; *p && n < 8; p++) if (*p == '\t') { *p = 0; f[n++] = p + 1; }
    int a = atoi(f[1]), id = top()->id;
#define IS(x) (!strcmp(f[0], x))
    if (IS("v") && a >= 0 && a < DG_NSIG) {
        G.val[a] = atof(f[2]);
        G.has[a] = 1;
        if (id == S_GRAPH && top()->arg == a) {
            if (G.nhist == NHIST) memmove(G.hist, G.hist + 1, (NHIST - 1) * sizeof G.hist[0]), G.nhist--;
            G.hist[G.nhist++] = (float)G.val[a];
        }
    } else if (IS("n") && a >= 0 && a < DG_NSIG) { if (!G.has[a]) G.has[a] = -1; }
    else if (IS("round")) { G.round = a; g80_redraw(G.a); }
    else if (IS("busy")) snprintf(G.busy, sizeof G.busy, "%s", f[1]);
    else if (IS("searching")) { G.ndev = 0; G.searching = 2; G.looked = G.silent = G.why = 0; G.busy[0] = 0; }
    else if (IS("dev")) {
        int k = 0;
        while (k < G.ndev && strcmp(G.dev[k].d.addr, f[2])) k++;
        if (k < 30) {
            if (k == G.ndev) G.ndev++;
            G.dev[k].inq = a;
            G.dev[k].likely = atoi(f[3]);
            G.dev[k].cod = atoi(f[4]);
            snprintf(G.dev[k].d.addr, 16, "%s", f[2]);
            if (f[5][0] && strcmp(f[5], "Unknown")) snprintf(G.dev[k].d.name, 64, "%s", f[5]);
            else snprintf(G.dev[k].d.name, 64, "No name (%s)", strlen(f[2]) == 12 ? f[2] + 8 : f[2]);
            for (; k > 0 && G.dev[k].likely > G.dev[k - 1].likely && !(id == S_SEARCH && top()->sel == k - 1 && top()->sel > 0); k--) {   /* dongles on top */
                __typeof__(G.dev[0]) t = G.dev[k]; G.dev[k] = G.dev[k - 1]; G.dev[k - 1] = t;
            }
        }
    } else if (IS("devend")) G.searching = 0;
    else if (IS("looked")) { G.looked = a; G.silent = atoi(f[2]); G.why = atoi(f[3]); }
    else if (IS("step") && a >= 1 && a <= 5) {
        G.step[a].state = !strcmp(f[2], "run") ? 1 : !strcmp(f[2], "ok") ? 2 : 3;
        if (f[3][0]) snprintf(G.step[a].text, sizeof G.step[a].text, "%s", f[3]);
        G.showcode[0] = 0;
        G.asktext[0] = 0;
    } else if (IS("ask")) snprintf(G.asktext, sizeof G.asktext, "%s", f[1]);
    else if (IS("code")) snprintf(G.showcode, sizeof G.showcode, "%s", f[1]);
    else if (IS("pin")) {
        G.pininq = a;
        snprintf(G.pindev.addr, 16, "%s", f[2]);
        snprintf(G.pindev.name, 64, "%s", f[3]);
        memset(G.pin, 0, sizeof G.pin);
        G.pinpos = 0;
        if (id == S_STEPS) G.n--;
        open_screen(S_PIN, 0);
    } else if (IS("paired")) remember(f[1], f[2]);
    else if (IS("forgot")) { forget(f[1]); g80_toast(G.a, "Forgotten. The car no longer knows this dongle.", 3000); while (G.n > 1 && top()->id != S_DONGLE) G.n--; enter(); }
    else if (IS("linked")) {
        G.link = K_LINKED;
        G.demo = !strcmp(f[2], "demo");
        G.car = atoi(f[5]);
        snprintf(G.lname, sizeof G.lname, "%s", f[1]);
        snprintf(G.laddr, sizeof G.laddr, "%s", f[2]);
        snprintf(G.adapter, sizeof G.adapter, "%s", f[3]);
        snprintf(G.volt, sizeof G.volt, "%s", f[4]);
        G.scanned = G.scanning = 0;
        G.ndtc = 0;
        memset(G.mod, 0, sizeof G.mod);
        if (strlen(G.laddr) == 12) remember(G.laddr, G.lname);
        if (id == S_STEPS && G.car) g80_timer_add(G.a, 700, 0, 0, steps_over, NULL);
    } else if (IS("fail")) {
        snprintf(G.failtext, sizeof G.failtext, "%s", f[2]);
        if (!strcmp(f[1], "clear")) { G.clearing = 0; g80_toast(G.a, f[2], 6000); G.failtext[0] = 0; }
        else if (!strcmp(f[1], "check")) { G.check = 2; }
        else if (!strcmp(f[1], "car")) { g80_toast(G.a, f[2], 4000); G.scanning = 0; if (G.ready == 1) G.ready = 3; if (G.info == 1) G.info = 2; }
        else {
            G.link = K_NONE;
            G.searching = 0;
            if (id != S_STEPS && id != S_SEARCH) g80_toast(G.a, f[2], 6000);
        }
    } else if (IS("lost")) {
        int was = G.link;
        G.link = K_NONE;
        G.scanning = G.clearing = G.searching = 0;
        if (G.check == 1) G.check = 4;
        const char *t = !strcmp(f[1], "call") ? "A call is coming in. The dongle was released for it." : !strcmp(f[1], "idle") ? "The dongle was released: nothing happened for a while." : "The connection to the dongle was lost.";
        snprintf(G.failtext, sizeof G.failtext, "%s", t);
        if (id == S_PIN || id == S_SEARCH) {        /* what the search found is not valid any more */
            if (id == S_PIN) G.n--;
            G.ndev = 0;
            enter();
        } else if (was != K_NONE && id != S_STEPS) g80_toast(G.a, t, 5000);
    } else if (IS("prog")) { G.prog = a; G.progn = atoi(f[2]); snprintf(G.progtext, sizeof G.progtext, "%s", f[3]); }
    else if (IS("start") && a >= 0 && a < DG_NMOD) {
        int k = 0;
        for (int i = 0; i < G.ndtc; i++) if (G.dtc[i].mod != a) G.dtc[k++] = G.dtc[i];
        G.ndtc = k;
        G.mod[a].state = G.mod[a].n = 0;
    } else if (IS("dtc") && a >= 0 && a < DG_NMOD && G.ndtc < MAXDTC) {
        code *c = &G.dtc[G.ndtc++];
        c->mod = a;
        snprintf(c->d.code, sizeof c->d.code, "%s", f[2]);
        c->d.status = atoi(f[3]);
        c->d.flags = atoi(f[4]);
        c->d.proto = atoi(f[5]);
    } else if (IS("mod") && a >= 0 && a < DG_NMOD) {
        G.mod[a].state = !strcmp(f[2], "ok") ? 1 : !strcmp(f[2], "nocodes") ? 2 : !strcmp(f[2], "silent") ? 3 : 4;
        G.mod[a].n = atoi(f[3]);
    } else if (IS("scanend")) {
        G.scanning = 0;
        G.scanned = a;
        if (G.clearing && id == S_SCAN) top()->sel = 0;
        if (a) { write_report(); if (G.clearing) { char t[120]; if (G.nclrbad) snprintf(t, sizeof t, "%d modules refused. Codes left: %d", G.nclrbad, G.ndtc); else snprintf(t, sizeof t, "Cleared. Codes left: %d", G.ndtc); g80_toast(G.a, t, 5000); } }
        G.clearing = 0;
    } else if (IS("clr")) { if (!atoi(f[2])) { G.nclrbad++; g80_log("clear %s: %s", DG_MODULES[a].name, f[3]); } }
    else if (IS("clearend")) { G.scanning = 1; G.ready = 0; }
    else if (IS("mil")) { G.mil = a; G.milcount = atoi(f[2]); }
    else if (IS("mon") && G.nmon < 16) { snprintf(G.mon[G.nmon].a, 48, "%s", f[1]); G.mon[G.nmon++].ok = atoi(f[2]); }
    else if (IS("kv")) { int v = atoi(f[2]); if (!strcmp(f[1], "mil_km")) G.milkm = v; else if (!strcmp(f[1], "clr_km")) G.clrkm = v; else G.warm = v; }
    else if (IS("frz")) snprintf(G.frz, sizeof G.frz, "%s", f[1]);
    else if (IS("frv") && G.nfrv < 8) { snprintf(G.frv[G.nfrv].a, 48, "%s", f[1]); dg_format((dg_unit)atoi(f[2]), atof(f[3]), G.us, G.frv[G.nfrv].b, 80); G.nfrv++; }
    else if (IS("readyend")) G.ready = a ? 2 : 3;
    else if (IS("id") && G.nid < 64) { G.id[G.nid].mod = a; snprintf(G.id[G.nid].k, 32, "%s", f[2]); snprintf(G.id[G.nid++].v, 100, "%s", f[3]); }
    else if (IS("infoend")) G.info = 2;
    else if (IS("hold")) G.checkhold = a;
    else if (IS("chk")) { G.checkstep = a; G.prog = 0; G.progn = 1; }
    else if (IS("checkend")) { if (G.check) { G.check = a ? 3 : 4; G.checkfound = atoi(f[2]); snprintf(G.checkfile, sizeof G.checkfile, "%s", f[3]); } }
#undef IS
}

static void pump(g80_app *a, void *ud)
{
    const char *pace = getenv("G80_DIAG_PACE");      /* tests: the least real time of a tick, in ms. The clock of a script does not wait for the engine process */
    if (pace) poll(NULL, 0, atoi(pace));
    char t[4096];
    ssize_t n;
    int any = 0;
    (void)ud;
    if (g80_headless(a) && G.fd >= 0) {      /* the script's clock is not a real one: every tick gets at least one line while the engine works */
        struct pollfd p = { G.fd, POLLIN, 0 };
        int i = top()->id, busy = G.link == K_BUSY || G.searching || G.scanning || G.clearing || G.ready == 1 || G.info == 1 || G.check == 1 || i == S_PAGE || i == S_GRAPH || i == S_TIRES;
        poll(&p, 1, busy ? 120 : 5);
    }
    while (G.fd >= 0 && (n = read(G.fd, t, sizeof t)) != 0) {
        if (n < 0) break;
        for (ssize_t i = 0; i < n; i++) {
            if (t[i] == '\n') { G.in[G.nin] = 0; if (G.nin) on_event(G.in); G.nin = 0; any = 1; }
            else if (G.nin + 1 < sizeof G.in) G.in[G.nin++] = t[i];
        }
        if (n < (ssize_t)sizeof t) break;
    }
    if (G.fd >= 0 && n == 0) { close(G.fd); G.fd = -1; G.link = K_NONE; G.scanning = 0; g80_toast(a, "Diagnostics has stopped inside. Close it and open it again.", 8000); any = 1; }
    G.tick++;
    int id = top()->id;
    if (id == S_CHECK && G.check == 2) {     /* waits for ignition on, engine off: asks again every 3 s, for two minutes */
        if (dg_now() > G.checkuntil) G.check = 5;
        else if (G.tick % 60 == 0) check_try();
        if (G.tick % 10 == 0) any = 1;
    }
    if (any || ((G.link == K_BUSY || G.searching || G.scanning || G.clearing || G.ready == 1 || G.info == 1 || G.check == 1) && G.tick % 2 == 0)) g80_redraw(a);
}

/* ---------------------------------------------------------------- list screens: rows */
__attribute__((format(printf, 5, 6)))
static row *add(int act, int arg, const char *t, const char *r, const char *f, ...)
{
    if (G.nrow >= MAXROW) return &G.rows[MAXROW - 1];
    row *o = &G.rows[G.nrow++];
    memset(o, 0, sizeof *o);
    snprintf(o->t, sizeof o->t, "%s", t);
    snprintf(o->r, sizeof o->r, "%s", r ? r : "");
    if (f) { va_list v; va_start(v, f); vsnprintf(o->s, sizeof o->s, f, v); va_end(v); }
    o->act = act;
    o->arg = arg;
    o->col = G80_COL_TEXT;
    o->rcol = G80_COL_TEXT2;
    return o;
}

enum { A_NONE, A_SEARCH, A_USB, A_DEMO, A_SAVED, A_DEV, A_CONNECT, A_FORGET, A_DISCONNECT, A_MODULE, A_CODE, A_CLEAR, A_CLEARYES, A_RESCAN, A_BACK, A_PAGE, A_SIG,
       A_REPORT, A_UNITS, A_ABOUT };

static int usb_there(void)
{
    glob_t g;
    if (getenv("G80_DIAG_USB")) return 1;
    int r = glob("/dev/ttyUSB*", 0, NULL, &g) == 0 && g.gl_pathc;
    globfree(&g);
    return r;
}

static int by_name(const void *a, const void *b) { return strcmp(*(char *const *)b, *(char *const *)a); }

static void build(void)
{
    screen *s = top();
    char b[200], c[80];
    row *r;
    G.nrow = 0;
    switch (s->id) {
    case S_DONGLE:
        if (G.link == K_LINKED) { r = add(A_DISCONNECT, 0, G.lname, "Connected", "%s, %s V. Push to disconnect.", G.adapter, G.volt); r->rcol = G80_COL_OK; }
        for (int i = 0; i < G.nsaved; i++) if (G.link != K_LINKED || strcmp(G.saved[i].addr, G.laddr)) add(A_SAVED, i, G.saved[i].name, "Saved", "Push to connect or forget");
        if (G.link != K_LINKED || G.demo) {
            add(A_SEARCH, 0, G.nsaved ? "Add another dongle" : "Search for the dongle", NULL, "Phone calls and music by Bluetooth pause until you leave this app");
            if (usb_there()) add(A_USB, 0, "USB cable", NULL, "An OBD cable in the car's USB port");
            if (!G.demo) add(A_DEMO, 0, "Demo car", NULL, "Try the app without a dongle");
        }
        break;
    case S_SAVED:
        add(A_CONNECT, s->arg, "Connect", NULL, NULL);
        add(A_FORGET, s->arg, "Forget this dongle", NULL, "Also removes it from the car's Bluetooth list");
        break;
    case S_SEARCH:
        for (int i = 0; i < G.ndev; i++) {
            r = add(A_DEV, i, G.dev[i].d.name, G.dev[i].likely == 2 ? "Dongle" : G.dev[i].likely ? "Maybe" : (G.dev[i].cod >> 8 & 31) == 2 ? "Phone" : "", NULL);
            if (G.dev[i].likely) r->rcol = G80_COL_OK; else r->col = G80_COL_TEXT2;
        }
        if (!G.searching) add(A_SEARCH, 1, "Search again", NULL, NULL);
        break;
    case S_SCAN:
        for (int pass = 0; pass < 3; pass++) {      /* with codes, without, silent */
            if (pass == 1 && G.scanned) {
                if (G.ndtc) add(A_CLEAR, -1, "Clear all codes", NULL, "Parked, ignition on, engine off");
                add(A_RESCAN, 0, "Scan again", NULL, G.report[0] ? "Saved as %s" : "%s", G.report[0] ? G.report : "The report could not be saved");
            }
            for (int i = 0; i < DG_NMOD; i++) {
                int st = G.mod[i].state, k = G.mod[i].n ? 0 : st == 3 || !st ? 2 : 1;
                if (k != pass || (!st && !(G.scanning && G.prog == i))) continue;
                if (G.mod[i].n) { snprintf(c, sizeof c, "%d code%s", G.mod[i].n, G.mod[i].n > 1 ? "s" : ""); r = add(A_MODULE, i, DG_MODULES[i].name, c, "%s", DG_MODULES[i].what); r->rcol = COL_BAD; }
                else {
                    r = add(st == 1 ? A_MODULE : A_NONE, i, DG_MODULES[i].name, !st ? "..." : st == 1 ? "OK" : st == 2 ? "No code reading" : st == 3 ? "Not there" : "Error", "%s", DG_MODULES[i].what);
                    if (st == 1) r->rcol = G80_COL_OK;
                    else if (st == 3) r->col = COL_DIM, r->rcol = COL_DIM;
                    else if (st == 4) r->rcol = G80_COL_WARN;
                }
            }
        }
        break;
    case S_MODULE:
        for (int i = 0; i < G.ndtc; i++) if (G.dtc[i].mod == s->arg) {
            describe(&G.dtc[i].d, b, sizeof b);
            r = add(A_CODE, i, G.dtc[i].d.code, state_text(G.dtc[i].d.flags, G.dtc[i].d.proto), "%s", b);
            r->rcol = G.dtc[i].d.flags & DG_F_NOW ? COL_BAD : G80_COL_WARN;
        }
        if (!G.nrow) add(A_NONE, 0, G.scanning ? "Reading..." : "No fault codes", NULL, NULL);
        else add(A_CLEAR, s->arg, "Clear the codes of this module", NULL, "Parked, ignition on, engine off");
        add(A_RESCAN, 1, "Read again", NULL, NULL);
        break;
    case S_CONFIRM:
        add(A_BACK, 0, "No, keep them", NULL, NULL);
        r = add(A_CLEARYES, s->arg, "Yes, clear the codes", NULL, NULL);
        r->col = COL_BAD;
        break;
    case S_LIVE:
        for (int i = 0; i < DG_PAGES; i++) {
            int n = 0;
            b[0] = 0;
            for (int k = 0; k < DG_NSIG; k++) if (DG_SIGNALS[k].page == i && n++ < 3) { size_t l = strlen(b); snprintf(b + l, sizeof b - l, "%s%s", l ? ", " : "", DG_SIGNALS[k].name); }
            snprintf(c, sizeof c, "%d values", n);
            add(A_PAGE, i, DG_PAGE_NAME[i], c, "%s", b);
        }
        break;
    case S_READY:
        if (G.ready == 1) break;
        if (G.ready == 3) { add(A_NONE, 0, "No answer from the engine computer", NULL, "Is the ignition on?"); break; }
        {
            int left = 0;
            for (int i = 0; i < G.nmon; i++) left += !G.mon[i].ok;
            r = add(A_NONE, 0, G.mil ? "Check engine lamp is on" : "Check engine lamp is off", G.mil ? "Fail" : "OK", "%d confirmed emissions code%s", G.milcount, G.milcount == 1 ? "" : "s");
            r->rcol = G.mil ? COL_BAD : G80_COL_OK;
            r = add(A_NONE, 0, left ? "Self-tests are not finished" : "All self-tests are finished", left ? "Not ready" : "Ready", left ? "%d left. Normal driving finishes them." : "An emissions test can read this car", left);
            r->rcol = left ? G80_COL_WARN : G80_COL_OK;
            for (int i = 0; i < G.nmon; i++) { r = add(A_NONE, 0, G.mon[i].a, G.mon[i].ok ? "Finished" : "Not finished", "Self-test"); r->rcol = G.mon[i].ok ? G80_COL_OK : G80_COL_WARN; }
            if (G.clrkm >= 0) { dg_format(DG_U_KM, G.us ? G.clrkm / 1.609344 : G.clrkm, 0, c, sizeof c); if (G.us) snprintf(c, sizeof c, "%.0f mi", G.clrkm / 1.609344); add(A_NONE, 0, "Driven since codes were cleared", c, "%d warm-ups", G.warm < 0 ? 0 : G.warm); }
            if (G.mil && G.milkm >= 0) { snprintf(c, sizeof c, G.us ? "%.0f mi" : "%.0f km", G.us ? G.milkm / 1.609344 : (double)G.milkm); add(A_NONE, 0, "Driven with the lamp on", c, NULL); }
            if (G.frz[0]) {
                const char *t = code_text(G.frz);
                add(A_NONE, 0, "When the first code was stored", G.frz, "%s", t ? t : "");
                for (int i = 0; i < G.nfrv; i++) add(A_NONE, 0, G.frv[i].a, G.frv[i].b, "At that moment");
            }
        }
        break;
    case S_INFO:
        for (int i = 0; i < G.nid; i++) add(A_NONE, 0, G.id[i].v, NULL, "%s%s%s", G.id[i].mod >= 0 ? DG_MODULES[G.id[i].mod].name : G.id[i].k, G.id[i].mod >= 0 ? ", " : "", G.id[i].mod >= 0 ? G.id[i].k : "");
        if (!G.nid && G.info == 2) add(A_NONE, 0, "No module gave its version", NULL, "Is the ignition on?");
        break;
    case S_REPORTS: {
        static char *names[400];
        static char store[400][44];
        int n = 0;
        char p[512];
        g80_save_path(G.a, "", p, sizeof p);
        DIR *d = opendir(p);
        for (struct dirent *e; d && n < 400 && (e = readdir(d));) if ((!strncmp(e->d_name, "report_", 7) || !strncmp(e->d_name, "car_check_", 10)) && strlen(e->d_name) < 40) { snprintf(store[n], 44, "%s", e->d_name); names[n] = store[n]; n++; }
        if (d) closedir(d);
        qsort(names, (size_t)n, sizeof names[0], by_name);
        for (int i = 0; i < n && i < MAXROW - 1; i++) add(A_REPORT, 0, names[i], NULL, "%s", names[i][0] == 'r' ? "Health scan" : "Car check: everything the car answered");
        if (!n) add(A_NONE, 0, "No reports yet", NULL, "Every health scan saves one here, on the card");
        break;
    }
    case S_SETTINGS:
        add(A_UNITS, 0, "Units", G.us ? "US" : "Metric", G.us ? "\xc2\xb0" "F, mph, psi" : "\xc2\xb0" "C, km/h, bar");
        add(A_ABOUT, 0, "About", NULL, "Version, sources and licences");
        break;
    default: break;
    }
    if (s->id != S_HOME && s->id != S_PAGE && s->sel >= G.nrow) s->sel = G.nrow ? G.nrow - 1 : 0;     /* those two have no rows */
}

static void act(int i)
{
    screen *s = top();
    if (i < 0 || i >= G.nrow) return;
    row r = G.rows[i];
    switch (r.act) {
    case A_SEARCH:
        steps_begin();
        G.link = K_NONE;
        G.ndev = 0;
        G.searching = 1;
        send_order("search");
        if (s->id == S_SEARCH) { s->sel = 0; s->scroll = 0; } else open_screen(S_SEARCH, 0);
        break;
    case A_USB: case A_DEMO:
        steps_begin();
        open_screen(S_STEPS, 0);
        send_order(r.act == A_USB ? "usb" : "demo");
        break;
    case A_SAVED: open_screen(S_SAVED, r.arg); break;
    case A_CONNECT: if (r.arg < G.nsaved) { G.n--; connect_saved(r.arg); } break;
    case A_FORGET: if (r.arg < G.nsaved) send_order("forget\t%s", G.saved[r.arg].addr); break;
    case A_DISCONNECT: send_order("release"); G.link = K_NONE; G.demo = 0; g80_toast(G.a, "Disconnected. Phone Bluetooth is back.", 3000); break;
    case A_DEV:
        steps_begin();
        G.searching = 0;
        snprintf(G.lname, sizeof G.lname, "%s", G.dev[r.arg].d.name);
        send_order("pair\t%d\t%s\t%s\tauto", G.dev[r.arg].inq, G.dev[r.arg].d.addr, G.dev[r.arg].d.name);
        open_screen(S_STEPS, 0);
        break;
    case A_MODULE: open_screen(S_MODULE, r.arg); break;
    case A_CODE: open_screen(S_CODE, r.arg); break;
    case A_CLEAR:
        if (G.scanning) break;
        if (G.parked != 1 && !G.demo) { g80_toast(G.a, "Shift to P first. Codes are cleared only when parked.", 4000); break; }
        open_screen(S_CONFIRM, r.arg + 1);
        break;
    case A_CLEARYES:
        G.n--;
        enter();
        if (G.parked != 1 && !G.demo) { g80_toast(G.a, "Shift to P first. Codes are cleared only when parked.", 4000); break; }
        G.clearing = 1;
        G.nclrbad = 0;
        if (r.arg) send_order("clear\t%d", r.arg - 1); else send_order("clear\tall");
        break;
    case A_RESCAN:
        if (G.link != K_LINKED) { int id = s->id, a = s->arg; G.n--; if (id == S_SCAN) G.scanned = 0; go(id, a); break; }
        start_scan(r.arg ? s->arg : -1);
        break;
    case A_BACK: back(); break;
    case A_PAGE: go(r.arg == 8 ? S_TIRES : S_PAGE, r.arg); break;
    case A_REPORT: view_file(r.t); open_screen(S_REPORT, 0); break;
    case A_UNITS: G.us = !G.us; save(); break;
    case A_ABOUT: open_screen(S_ABOUT, 0); break;
    default: break;
    }
    g80_redraw(G.a);
}

/* ---------------------------------------------------------------- start screen */
enum { T_SCAN, T_LIVE, T_TIRES, T_READY, T_INFO, T_REPORTS, T_DONGLE, T_CHECK, T_SETTINGS, T_N };
static const char *const TILE[T_N] = { "Health scan", "Live data", "Tires", "Emissions", "Vehicle", "Reports", "Dongle", "Car check", "Settings" };
static const char *const TILE2[T_N] = { "Fault codes, all modules", "Values and graphs", "Pressure, temperature", "Ready for a test?", "VIN, module versions", "Saved on the card", "Pair and connect", "Read everything once", "Units, about" };

static void tile_open(int t)
{
    static const int S[T_N] = { S_SCAN, S_LIVE, S_TIRES, S_READY, S_INFO, S_REPORTS, S_DONGLE, S_CHECK, S_SETTINGS };
    if (t == T_CHECK && G.parked != 1) { g80_toast(G.a, "Shift to P first. The car check runs only when parked.", 4000); return; }
    if (t == T_SCAN && G.link == K_LINKED && !G.scanning) G.scanned = 0;
    go(S[t], 0);
}

static void tile_box(int i, double *x, double *y, double *w, double *h) { *w = 392; *h = 164; *x = 32 + (i % 3) * 412; *y = TOP + 14 + (i / 3) * 178; }

static void icon(cairo_t *cr, int t, double x, double y, uint32_t col)      /* 56 x 56 */
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    g80_set_color(cr, col);
    cairo_set_line_width(cr, 4);
    cairo_set_line_cap(cr, CAIRO_LINE_CAP_ROUND);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
#define ML(a, b) cairo_move_to(cr, a, b)
#define LL(a, b) cairo_line_to(cr, a, b)
    switch (t) {
    case T_SCAN: cairo_arc(cr, 24, 24, 18, 0, 6.2832); cairo_stroke(cr); ML(38, 38); LL(52, 52); ML(14, 24); LL(20, 24); LL(24, 16); LL(28, 32); LL(31, 24); LL(35, 24); break;
    case T_LIVE: ML(4, 4); LL(4, 52); LL(52, 52); ML(12, 40); LL(22, 24); LL(32, 32); LL(48, 10); break;
    case T_TIRES: cairo_arc(cr, 28, 28, 24, 0, 6.2832); cairo_new_sub_path(cr); cairo_arc(cr, 28, 28, 12, 0, 6.2832); cairo_stroke(cr); for (int i = 0; i < 5; i++) { double a = i * 1.2566 - 1.57; ML(28 + 4 * cos(a), 28 + 4 * sin(a)); LL(28 + 11 * cos(a), 28 + 11 * sin(a)); } break;
    case T_READY: cairo_arc(cr, 28, 28, 24, 0, 6.2832); cairo_new_sub_path(cr); ML(16, 29); LL(25, 38); LL(41, 19); break;
    case T_INFO: ML(4, 34); LL(8, 24); LL(16, 14); LL(38, 14); LL(46, 24); LL(52, 28); LL(52, 38); LL(4, 38); cairo_close_path(cr); cairo_stroke(cr); cairo_arc(cr, 15, 40, 6, 0, 6.2832); cairo_new_sub_path(cr); cairo_arc(cr, 41, 40, 6, 0, 6.2832); break;
    case T_REPORTS: ML(10, 4); LL(36, 4); LL(46, 14); LL(46, 52); LL(10, 52); cairo_close_path(cr); ML(18, 22); LL(38, 22); ML(18, 32); LL(38, 32); ML(18, 42); LL(30, 42); break;
    case T_DONGLE: ML(6, 14); LL(50, 14); LL(44, 42); LL(12, 42); cairo_close_path(cr); cairo_stroke(cr); for (int i = 0; i < 4; i++) { ML(17 + i * 7.3, 22); LL(17 + i * 7.3, 24); ML(19 + i * 6, 33); LL(19 + i * 6, 35); } break;
    case T_CHECK: ML(10, 10); LL(46, 10); LL(46, 52); LL(10, 52); cairo_close_path(cr); ML(21, 4); LL(35, 4); ML(18, 24); LL(22, 28); LL(28, 20); ML(34, 25); LL(39, 25); ML(18, 40); LL(22, 44); LL(28, 36); ML(34, 41); LL(39, 41); break;
    default: for (int i = 0; i < 3; i++) { double yy = 12 + i * 16; ML(4, yy); LL(52, yy); cairo_stroke(cr); cairo_arc(cr, i == 1 ? 38 : 18, yy, 6, 0, 6.2832); cairo_fill(cr); } break;
    }
    cairo_stroke(cr);
    cairo_restore(cr);
}

static void clip_text(cairo_t *cr, g80_font f, double px, double x, double y, double w, uint32_t col, const char *t)    /* one line, "..." when it is too long */
{
    char b[200];
    snprintf(b, sizeof b, "%s", t);
    size_t n = strlen(b);
    if (g80_text_width(cr, f, px, b) > w)
        while (n > 1) {
            do n--; while (n > 1 && ((unsigned char)b[n] & 0xC0) == 0x80);
            strcpy(b + (n < sizeof b - 4 ? n : sizeof b - 4), "...");
            if (g80_text_width(cr, f, px, b) <= w) break;
        }
    g80_text(cr, f, px, x, y, col, b);
}

static void panel(cairo_t *cr, double x, double y, double w, double h, int sel)
{
    g80_round_rect(cr, x, y, w, h, 14);
    g80_set_color(cr, sel ? 0x1f4a73ffu : G80_COL_PANEL);
    cairo_fill(cr);
    if (sel) g80_focus_ring(cr, x, y, w, h, 14);
}

static void spinner(cairo_t *cr, double x, double y, double r)
{
    double a = (double)(G.tick % 24) / 24 * 6.2832;
    cairo_set_line_width(cr, r / 4);
    g80_set_color(cr, 0x2a4a68ffu);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, 0, 6.2832);
    cairo_stroke(cr);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_new_sub_path(cr);
    cairo_arc(cr, x, y, r, a, a + 1.6);
    cairo_stroke(cr);
}

static void bar(cairo_t *cr, double x, double y, double w, double part)
{
    g80_round_rect(cr, x, y, w, 12, 6);
    g80_set_color(cr, 0x2a4a68ffu);
    cairo_fill(cr);
    if (part > 1) part = 1;
    g80_round_rect(cr, x, y, w * part < 12 ? 12 : w * part, 12, 6);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_fill(cr);
}

static void draw_top(cairo_t *cr, const char *title)
{
    char b[120];
    uint32_t c = COL_DIM;
    if (G.link == K_LINKED && G.demo) { snprintf(b, sizeof b, "DEMO CAR"); c = G80_COL_WARN; }
    else if (G.link == K_LINKED) { snprintf(b, sizeof b, "%.24s  %s V", G.lname, G.volt); c = G.car ? G80_COL_OK : G80_COL_WARN; }
    else if (G.link == K_BUSY) { snprintf(b, sizeof b, "Connecting"); c = G80_COL_FOCUS; }
    else snprintf(b, sizeof b, G.searching ? "Searching" : "No dongle");
    double w = g80_text_width(cr, G80_FONT_REGULAR, 30, b);
    clip_text(cr, G80_FONT_BOLD, 44, 32, 54, W - w - 140, G80_COL_TEXT, title);
    g80_text(cr, G80_FONT_REGULAR, 30, W - 32 - w, 50, c == COL_DIM ? G80_COL_TEXT2 : c, b);
    g80_set_color(cr, c);
    cairo_new_path(cr), cairo_arc(cr, W - 32 - w - 22, 40, 9, 0, 6.2832);
    cairo_fill(cr);
}

static void draw_rows(cairo_t *cr, double y0, double h)
{
    screen *s = top();
    double max = G.nrow * ROW - h;
    if (max < 0) max = 0;
    if (!G.drag) {
        if (s->sel * ROW < s->scroll) s->scroll = s->sel * ROW;
        if ((s->sel + 1) * ROW > s->scroll + h) s->scroll = (s->sel + 1) * ROW - h;
    }
    if (s->scroll > max) s->scroll = max;
    if (s->scroll < 0) s->scroll = 0;
    cairo_save(cr);
    cairo_rectangle(cr, 0, y0, W, h);
    cairo_clip(cr);
    for (int i = 0; i < G.nrow; i++) {
        double y = y0 + i * ROW - s->scroll;
        if (y > y0 + h || y + ROW < y0) continue;
        row *r = &G.rows[i];
        panel(cr, 32, y + 4, W - 64, ROW - 10, i == s->sel);
        double rw = r->r[0] ? g80_text_width(cr, G80_FONT_BOLD, 34, r->r) : 0;
        clip_text(cr, G80_FONT_BOLD, 36, 56, r->s[0] ? y + 44 : y + 62, W - 140 - rw, r->col, r->t);
        if (r->s[0]) clip_text(cr, G80_FONT_REGULAR, 30, 56, y + 82, W - 130 - rw, G80_COL_TEXT2, r->s);
        if (r->r[0]) g80_text(cr, G80_FONT_BOLD, 34, W - 58 - rw, y + 62, r->rcol, r->r);
    }
    if (max > 0) {
        double bh = h * h / (G.nrow * ROW);
        g80_set_color(cr, 0x4a6a88ffu);
        g80_round_rect(cr, W - 20, y0 + (h - bh) * s->scroll / max, 8, bh, 4);
        cairo_fill(cr);
    }
    cairo_restore(cr);
}

/* ---------------------------------------------------------------- special screens */
static void draw_plug(cairo_t *cr, double x, double y, double k)     /* the socket under the dash */
{
    cairo_save(cr);
    cairo_translate(cr, x, y);
    cairo_scale(cr, k, k);
    cairo_set_line_width(cr, 3);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    ML(0, 0); LL(150, 0); LL(132, 72); LL(18, 72); cairo_close_path(cr);
    g80_set_color(cr, 0x1b3350ffu);
    cairo_fill_preserve(cr);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_stroke(cr);
    for (int i = 0; i < 8; i++) { cairo_rectangle(cr, 22 + i * 14, 16, 7, 12); cairo_rectangle(cr, 27 + i * 12.6, 44, 7, 12); }
    cairo_fill(cr);
    cairo_restore(cr);
}

static void draw_dongle(cairo_t *cr)
{
    double y = TOP + 8;
    if (!G.nsaved && G.link != K_LINKED) {
        static const char *const T[] = { "Plug the dongle in under the dash.", "Switch the ignition on.", "Search, and pick it from the list." };
        draw_plug(cr, 70, y + 40, 1.5);
        for (int i = 0; i < 3; i++) {
            char n[4];
            snprintf(n, sizeof n, "%d", i + 1);
            g80_set_color(cr, G80_COL_PRESSED);
            cairo_new_path(cr), cairo_arc(cr, 370, y + 36 + i * 66, 24, 0, 6.2832);
            cairo_fill(cr);
            g80_text(cr, G80_FONT_BOLD, 32, 370 - g80_text_width(cr, G80_FONT_BOLD, 32, n) / 2, y + 47 + i * 66, G80_COL_TEXT, n);
            g80_text(cr, G80_FONT_REGULAR, 36, 420, y + 48 + i * 66, G80_COL_TEXT, T[i]);
        }
        y += 218;
    }
    draw_rows(cr, y, H - y - 8);
}

/* It goes on by itself: one thing at a time that may help meanwhile. The phone first: it would take the dongle again as soon as that is plugged in.
 * The OBD socket has power with the ignition off, so only unplugging restarts a dongle. */
static const char *search_text(void)
{
    static char b[100];
    int dongle = 0;
    for (int i = 0; i < G.ndev; i++) dongle |= G.dev[i].likely;
    if (dongle) return "Pick your dongle";
    if (!G.searching) return "Nothing found. Unplug the dongle and plug it in again.";
    if (G.silent && G.why == 1004) return "The car is connecting to a phone. Please wait.";
    if (G.silent) { snprintf(b, sizeof b, "The car's Bluetooth does not search (error %d). Trying again...", G.why); return b; }
    static const char *const T[] = { "Turn off Bluetooth on your phone.", "Unplug the dongle. Wait 5 seconds. Plug it in again.", "Is the dongle's light on? If not, turn the ignition on." };
    return G.looked < 1 ? "Searching..." : T[(G.looked - 1) / 2 % 3];
}

static void draw_search(cairo_t *cr)
{
    double cx = 190, cy = TOP + 200;
    for (int i = 1; i <= 3; i++) { cairo_set_line_width(cr, 2); g80_set_color(cr, 0x24435fffu); cairo_new_sub_path(cr); cairo_arc(cr, cx, cy, i * 48, 0, 6.2832); cairo_stroke(cr); }
    if (G.searching) {
        double a = (double)(G.tick % 60) / 60 * 6.2832;
        for (int i = 0; i < 12; i++) {
            cairo_move_to(cr, cx, cy);
            cairo_arc(cr, cx, cy, 144, a - i * 0.06 - 0.06, a - i * 0.06);
            cairo_close_path(cr);
            cairo_set_source_rgba(cr, 0.25, 0.66, 0.96, 0.4 * (12 - i) / 12);
            cairo_fill(cr);
        }
        double p = (double)(G.tick % 40) / 40;
        cairo_set_source_rgba(cr, 0.25, 0.66, 0.96, 1 - p);
        cairo_new_sub_path(cr);
        cairo_new_path(cr), cairo_arc(cr, cx, cy, 20 + p * 124, 0, 6.2832);
        cairo_stroke(cr);
    }
    for (int i = 0; i < G.ndev && i < 12; i++) {
        double a = i * 2.4 + 0.6, r = G.dev[i].likely ? 70 : 118;
        g80_set_color(cr, G.dev[i].likely ? G80_COL_OK : COL_DIM);
        cairo_new_path(cr), cairo_arc(cr, cx + r * cos(a), cy + r * sin(a), G.dev[i].likely ? 11 : 7, 0, 6.2832);
        cairo_fill(cr);
    }
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_new_path(cr), cairo_arc(cr, cx, cy, 10, 0, 6.2832);
    cairo_fill(cr);
    g80_text_box(cr, G80_FONT_REGULAR, 32, 28, 24, TOP + 360, 330, 170, G80_ALIGN_CENTER, G.failtext[0] ? G80_COL_WARN : G80_COL_TEXT,
                 G.failtext[0] ? G.failtext : G.busy[0] && G.searching ? G.busy : search_text());
    cairo_save(cr);     /* the list takes the right side */
    cairo_translate(cr, 372, 0);
    cairo_scale(cr, 1, 1);
    screen *s = top();
    double h = H - TOP - 16;
    if (!G.drag) { if (s->sel * ROW < s->scroll) s->scroll = s->sel * ROW; if ((s->sel + 1) * ROW > s->scroll + h) s->scroll = (s->sel + 1) * ROW - h; }
    cairo_rectangle(cr, 0, TOP, W - 372, h);
    cairo_clip(cr);
    for (int i = 0; i < G.nrow; i++) {
        double y = TOP + i * ROW - s->scroll, w = W - 372 - 32;
        row *r = &G.rows[i];
        if (y > H || y + ROW < TOP) continue;
        panel(cr, 4, y + 4, w - 4, ROW - 10, i == s->sel);
        double rw = r->r[0] ? g80_text_width(cr, G80_FONT_BOLD, 32, r->r) : 0;
        clip_text(cr, G80_FONT_BOLD, 38, 30, y + 64, w - 80 - rw, r->col, r->t);
        if (r->r[0]) g80_text(cr, G80_FONT_BOLD, 32, w - 24 - rw, y + 63, r->rcol, r->r);
    }
    cairo_restore(cr);
}

static void draw_steps(cairo_t *cr)
{
    static const char *const T[] = { "", "Pair", "Find its serial line", "Connect", "Check the dongle", "Talk to the car" };
    int first = G.step[1].state || G.step[2].state || !G.step[4].state ? 1 : G.step[3].state ? 3 : 4;
    double y = TOP + 16;
    for (int i = first; i <= 5; i++, y += 76) {
        int s = G.step[i].state;
        double cx = 74, cy = y + 32;
        if (s == 1) spinner(cr, cx, cy, 20);
        else {
            g80_set_color(cr, s == 2 ? G80_COL_OK : s == 3 ? COL_BAD : 0x2a4a68ffu);
            cairo_new_path(cr), cairo_arc(cr, cx, cy, 20, 0, 6.2832);
            if (s) cairo_fill(cr); else { cairo_set_line_width(cr, 3); cairo_stroke(cr); }
            cairo_set_line_width(cr, 5);
            g80_set_color(cr, 0x06101affu);
            if (s == 2) { ML(cx - 9, cy + 1); LL(cx - 2, cy + 8); LL(cx + 10, cy - 7); cairo_stroke(cr); }
            if (s == 3) { ML(cx - 7, cy - 7); LL(cx + 7, cy + 7); ML(cx + 7, cy - 7); LL(cx - 7, cy + 7); cairo_stroke(cr); }
        }
        g80_text(cr, G80_FONT_BOLD, 36, 120, y + 45, s ? G80_COL_TEXT : COL_DIM, T[i]);
        if (i == 4 && s == 2) clip_text(cr, G80_FONT_REGULAR, 30, 540, y + 44, 700, G80_COL_TEXT2, G.step[i].text);
        if (i == 5 && s == 2) g80_text(cr, G80_FONT_REGULAR, 30, 540, y + 44, G80_COL_TEXT2, "It answers");
    }
    y = H - 142;
    const char *t = "The phone's Bluetooth is paused until you leave this app.";
    uint32_t c = G80_COL_TEXT2;
    char b[300];
    if (G.failtext[0]) { snprintf(b, sizeof b, "%s", G.failtext); t = b; c = G80_COL_WARN; }
    else if (G.asktext[0]) { t = G.asktext; c = G80_COL_WARN; }
    else if (G.showcode[0]) { snprintf(b, sizeof b, "Pairing code %s", G.showcode); t = b; c = G80_COL_TEXT; }
    else if (G.link == K_LINKED && !G.car) { t = "The dongle works, but the car does not answer. Switch the ignition on, then push the dial."; c = G80_COL_WARN; }
    else if (G.step[4].state && !G.step[3].state) t = "";
    g80_text_box(cr, G80_FONT_REGULAR, 34, 28, 40, y, W - 80, 110, G80_ALIGN_LEFT, c, t);
    if (G.failtext[0] && G.link == K_NONE) g80_text(cr, G80_FONT_BOLD, 30, 40, H - 14, G80_COL_FOCUS, "Push the dial to try again. BACK to leave.");
}

static void draw_pin(cairo_t *cr)
{
    char b[120];
    snprintf(b, sizeof b, "The PIN of %.40s", G.pindev.name);
    g80_text(cr, G80_FONT_REGULAR, 36, 100, TOP + 62, G80_COL_TEXT, b);
    g80_text(cr, G80_FONT_REGULAR, 30, 100, TOP + 106, G80_COL_TEXT2, "1234 and 0000 did not work. Look on the dongle or its box.");
    for (int i = 0; i < 5; i++) {
        double x = 100 + i * 170, y = TOP + 160, w = i < 4 ? 140 : 380;
        panel(cr, x, y, w, 190, G.pinpos == i);
        if (i < 4) {
            snprintf(b, sizeof b, "%d", G.pin[i]);
            g80_text(cr, G80_FONT_BOLD, 110, x + 70 - g80_text_width(cr, G80_FONT_BOLD, 110, b) / 2, y + 134, G80_COL_TEXT, b);
        } else g80_text(cr, G80_FONT_BOLD, 44, x + 190 - g80_text_width(cr, G80_FONT_BOLD, 44, "Pair") / 2, y + 110, G80_COL_TEXT, "Pair");
    }
    g80_text(cr, G80_FONT_REGULAR, 30, 100, TOP + 420, G80_COL_TEXT2, "Turn: change the digit. Push: next digit. Touch works too.");
}

static void pin_done(void)
{
    char p[8];
    snprintf(p, sizeof p, "%d%d%d%d", G.pin[0], G.pin[1], G.pin[2], G.pin[3]);
    steps_begin();
    G.n--;
    open_screen(S_STEPS, 0);
    send_order("pair\t%d\t%s\t%s\t%s", G.pininq, G.pindev.addr, G.pindev.name, p);
}

static void draw_code(cairo_t *cr)
{
    const code *c = &G.dtc[top()->arg < G.ndtc ? top()->arg : 0];
    char b[260], t[60];
    g80_text(cr, G80_FONT_BOLD, 72, 40, TOP + 84, G80_COL_TEXT, c->d.code);
    snprintf(t, sizeof t, "%s", state_text(c->d.flags, c->d.proto));
    g80_text(cr, G80_FONT_BOLD, 36, 480, TOP + 76, c->d.flags & DG_F_NOW ? COL_BAD : G80_COL_WARN, t);
    g80_text(cr, G80_FONT_REGULAR, 32, 40, TOP + 136, G80_COL_TEXT2, DG_MODULES[c->mod].name);
    describe(&c->d, b, sizeof b);
    g80_text_box(cr, G80_FONT_REGULAR, 40, 30, 40, TOP + 156, W - 80, 150, G80_ALIGN_LEFT, G80_COL_TEXT, b);
    const char *h = c->d.flags & DG_F_NOW ? "The fault is there right now. Clearing the code will not make it go away."
        : c->d.flags & DG_F_PENDING && !(c->d.flags & DG_F_STORED) ? "The car saw this once and is watching. It becomes a stored code if it happens again."
        : c->d.flags & DG_F_PERMANENT && !(c->d.flags & DG_F_STORED) ? "Only the car can remove this one, after its self-test has passed while driving."
        : "The fault was seen before and is not active now. Clear it, and see if it returns.";
    g80_text_box(cr, G80_FONT_REGULAR, 32, 28, 40, TOP + 330, W - 80, 100, G80_ALIGN_LEFT, G80_COL_TEXT2, h);
    snprintf(b, sizeof b, "Status byte %02X, read by %s", (unsigned)c->d.status, c->d.proto == DG_DTC_UDS ? "UDS" : c->d.proto == DG_DTC_KWP ? "KWP2000" : "OBD-II");
    g80_text(cr, G80_FONT_REGULAR, 30, 40, H - 24, COL_DIM, b);
}

static int page_count(int p) { int n = 0; for (int i = 0; i < DG_NSIG; i++) n += DG_SIGNALS[i].page == p; return n; }
static int page_sig(int p, int k) { for (int i = 0; i < DG_NSIG; i++) if (DG_SIGNALS[i].page == p && k-- == 0) return i; return 0; }

static void value_text(int i, char *b, size_t n)
{
    if (G.has[i] == 1) dg_format(DG_SIGNALS[i].unit, G.val[i], G.us, b, n);
    else snprintf(b, n, "%s", G.has[i] ? "Not here" : "...");
}

static void draw_page(cairo_t *cr)
{
    screen *s = top();
    int n = page_count(s->arg);
    double h = H - TOP - 8, rows = (n + 1) / 2;
    int r = s->sel / 2;
    if (!G.drag) { if (r * 108 < s->scroll) s->scroll = r * 108; if ((r + 1) * 108 > s->scroll + h) s->scroll = (r + 1) * 108 - h; }
    if (s->scroll > rows * 108 - h) s->scroll = rows * 108 - h;
    if (s->scroll < 0) s->scroll = 0;
    cairo_save(cr);
    cairo_rectangle(cr, 0, TOP, W, h);
    cairo_clip(cr);
    for (int k = 0; k < n; k++) {
        int i = page_sig(s->arg, k);
        double x = 32 + (k & 1) * 614, y = TOP + (k / 2) * 108 - s->scroll;
        if (y > H || y < TOP - 108) continue;
        char b[40];
        panel(cr, x, y + 4, 602, 100, k == s->sel);
        value_text(i, b, sizeof b);
        double w = g80_text_width(cr, G80_FONT_BOLD, 42, b);
        clip_text(cr, G80_FONT_REGULAR, 30, x + 20, y + 64, 550 - w, G80_COL_TEXT2, DG_SIGNALS[i].name);
        g80_text(cr, G80_FONT_BOLD, 42, x + 582 - w, y + 69, G.has[i] == 1 ? G80_COL_TEXT : COL_DIM, b);
    }
    cairo_restore(cr);
}

static void draw_graph(cairo_t *cr)
{
    const dg_signal *s = &DG_SIGNALS[top()->arg];
    char b[60];
    value_text(top()->arg, b, sizeof b);
    g80_text(cr, G80_FONT_BOLD, 84, 40, TOP + 84, G80_COL_TEXT, b);
    double x0 = 150, y0 = TOP + 124, w = W - 190, h = H - y0 - 60;
    g80_set_color(cr, 0x0b1a2affu);
    cairo_rectangle(cr, x0, y0, w, h);
    cairo_fill(cr);
    if (G.nhist < 2) { g80_text(cr, G80_FONT_REGULAR, 32, x0 + 24, y0 + 50, G80_COL_TEXT2, G.has[top()->arg] < 0 ? "This car does not give this value" : "Waiting for values..."); return; }
    double lo = 1e30, hi = -1e30, sum = 0;
    for (int i = 0; i < G.nhist; i++) { double v = dg_convert(s->unit, (double)G.hist[i], G.us, NULL, NULL); if (v < lo) lo = v; if (v > hi) hi = v; sum += v; }
    int dec;
    const char *suf;
    dg_convert(s->unit, 0, G.us, &suf, &dec);
    snprintf(b, sizeof b, "Low %.*f   High %.*f   Average %.*f", dec, lo, dec, hi, dec, sum / G.nhist);
    g80_text(cr, G80_FONT_REGULAR, 32, W - 40 - g80_text_width(cr, G80_FONT_REGULAR, 32, b), TOP + 76, G80_COL_TEXT2, b);
    double pad = (hi - lo) * 0.12;
    if (pad < 0.6 * pow(10, -dec)) pad = 0.6 * pow(10, -dec);
    lo -= pad; hi += pad;
    for (int i = 0; i <= 4; i++) {
        double y = y0 + h * i / 4;
        g80_set_color(cr, 0x24435fffu);
        cairo_set_line_width(cr, 1);
        ML(x0, y); LL(x0 + w, y); cairo_stroke(cr);
        snprintf(b, sizeof b, "%.*f", hi - lo < 4 && dec < 2 ? dec + 1 : dec, hi - (hi - lo) * i / 4);
        g80_text(cr, G80_FONT_REGULAR, 26, x0 - 14 - g80_text_width(cr, G80_FONT_REGULAR, 26, b), y + 9, G80_COL_TEXT2, b);
    }
    for (int i = 0; i < G.nhist; i++) {
        double x = x0 + w * i / (NHIST - 1), y = y0 + h * (hi - dg_convert(s->unit, (double)G.hist[i], G.us, NULL, NULL)) / (hi - lo);
        if (i) LL(x, y); else ML(x, y);
    }
    cairo_set_line_width(cr, 4);
    cairo_set_line_join(cr, CAIRO_LINE_JOIN_ROUND);
    g80_set_color(cr, G80_COL_FOCUS);
    cairo_stroke(cr);
    g80_text(cr, G80_FONT_REGULAR, 30, x0, H - 16, G80_COL_TEXT2, "Turn the dial for the next value");
}

static void draw_tires(cairo_t *cr)
{
    double p[4], hi = 0;
    int ok[4], base = page_sig(8, 0);
    for (int i = 0; i < 4; i++) { ok[i] = G.has[base + i] == 1 && G.val[base + i] > 0.05; p[i] = G.val[base + i]; if (ok[i] && p[i] > hi) hi = p[i]; }
    double cx = W / 2.0, y = TOP + 26;      /* the car from above */
    g80_round_rect(cr, cx - 100, y, 200, 460, 70);
    g80_set_color(cr, 0x14283cffu);
    cairo_fill_preserve(cr);
    g80_set_color(cr, 0x35587affu);
    cairo_set_line_width(cr, 3);
    cairo_stroke(cr);
    g80_round_rect(cr, cx - 74, y + 128, 148, 62, 22); g80_set_color(cr, 0x24435fffu); cairo_fill(cr);
    g80_round_rect(cr, cx - 70, y + 340, 140, 46, 18); cairo_fill(cr);
    g80_round_rect(cr, cx - 78, y + 206, 156, 120, 14); g80_set_color(cr, 0x1b3350ffu); cairo_fill(cr);
    for (int i = 0; i < 4; i++) {
        int right = i & 1, rear = i >> 1, low = ok[i] && p[i] < hi * 0.88;
        double tx = right ? cx + 92 : cx - 120, ty = y + (rear ? 330 : 60);
        uint32_t c = !ok[i] ? COL_DIM : low ? COL_BAD : G80_COL_OK;
        g80_round_rect(cr, tx, ty, 28, 88, 10);
        g80_set_color(cr, c);
        cairo_fill(cr);
        double bx = right ? cx + 160 : 40, by = y + (rear ? 270 : 0);
        char a[40], b[40];
        static const char *const N[] = { "Front left", "Front right", "Rear left", "Rear right" };
        panel(cr, bx, by, 440, 190, 0);
        g80_text(cr, G80_FONT_REGULAR, 32, bx + 26, by + 48, G80_COL_TEXT2, N[i]);
        if (ok[i]) dg_format(DG_U_BAR, p[i], G.us, a, sizeof a); else snprintf(a, sizeof a, "%s", G.has[base + i] ? "No signal" : "...");
        g80_text(cr, G80_FONT_BOLD, ok[i] ? 76 : 48, bx + 26, by + 128, ok[i] && !low ? G80_COL_TEXT : c, a);
        if (ok[i] && G.has[base + 4 + i] == 1) { dg_format(DG_U_C, G.val[base + 4 + i], G.us, b, sizeof b); g80_text(cr, G80_FONT_REGULAR, 40, bx + 414 - g80_text_width(cr, G80_FONT_REGULAR, 40, b), by + 126, G80_COL_TEXT2, b); }
        if (low) g80_text(cr, G80_FONT_REGULAR, 30, bx + 26, by + 172, COL_BAD, "Lower than the others");
    }
    if (G.has[base] && !ok[0] && !ok[1] && !ok[2] && !ok[3]) g80_text(cr, G80_FONT_REGULAR, 30, 40, H - 14, G80_COL_TEXT2, "The sensors wake up after a few minutes of driving.");
}

static void draw_check(cairo_t *cr)
{
    static const char *const S[] = { "", "Reading fault codes", "Reading versions", "Reading live values", "Looking for more modules", "Reading the modules found" };
    char b[200];
    if (G.check == 1 && G.checkstep) {
        snprintf(b, sizeof b, "Step 2 of 3");
        g80_text(cr, G80_FONT_REGULAR, 36, 60, TOP + 80, G80_COL_TEXT2, b);
        g80_text(cr, G80_FONT_BOLD, 56, 60, TOP + 170, G80_COL_TEXT, "Wait. The car is being read.");
        snprintf(b, sizeof b, "%d of 5: %s", G.checkstep, S[G.checkstep]);
        g80_text(cr, G80_FONT_REGULAR, 38, 60, TOP + 250, G80_COL_TEXT, b);
        bar(cr, 60, TOP + 280, W - 120, (G.checkstep - 1 + (G.progn ? (double)G.prog / G.progn : 0)) / 5);
        g80_text(cr, G80_FONT_REGULAR, 32, 60, TOP + 340, G80_COL_TEXT2, G.progtext);
        spinner(cr, W - 90, TOP + 70, 26);
        return;
    }
    if (G.check == 3 || G.check == 4 || G.check == 5) {
        g80_text(cr, G80_FONT_REGULAR, 36, 60, TOP + 80, G80_COL_TEXT2, "Step 3 of 3");
        g80_text(cr, G80_FONT_BOLD, 56, 60, TOP + 170, G.check == 3 ? G80_COL_OK : G80_COL_WARN, G.check == 3 ? "Done. The report is on the card." : G.check == 4 ? "Stopped early. The report is saved." : "Nothing was read.");
        if (G.check != 5) snprintf(b, sizeof b, "%d modules answered. %s", G.checkfound, G.checkfile);
        else snprintf(b, sizeof b, "The ignition was off, or the engine was running.");
        g80_text(cr, G80_FONT_REGULAR, 36, 60, TOP + 240, G80_COL_TEXT, b);
        g80_text(cr, G80_FONT_REGULAR, 36, 60, TOP + 320, G80_COL_TEXT2, "BACK closes this.");
        return;
    }
    g80_text(cr, G80_FONT_REGULAR, 36, 60, TOP + 80, G80_COL_TEXT2, "Step 1 of 3");
    if (G.check == 1 && G.checkhold) {      /* it must last: see lasting() in dg_engine.c */
        g80_text(cr, G80_FONT_BOLD, 56, 60, TOP + 170, G80_COL_OK, "Good. Leave the ignition on.");
        snprintf(b, sizeof b, "%d", G.checkhold);
        g80_text(cr, G80_FONT_BOLD, 120, 60, TOP + 420, G80_COL_FOCUS, b);
        return;
    }
    g80_text(cr, G80_FONT_BOLD, 56, 60, TOP + 170, G80_COL_TEXT, "Ignition on, engine off");
    g80_text(cr, G80_FONT_REGULAR, 38, 60, TOP + 236, G80_COL_TEXT, "Is the engine running? Press START to stop it.");
    g80_text(cr, G80_FONT_REGULAR, 38, 60, TOP + 288, G80_COL_TEXT, "Then press START twice, foot off the brake.");
    uint64_t now = dg_now();
    if (G.checkuntil > now) { snprintf(b, sizeof b, "%d", (int)((G.checkuntil - now) / 1000) + 1); g80_text(cr, G80_FONT_BOLD, 120, 60, TOP + 420, G80_COL_FOCUS, b); }
}

static void draw_text_lines(cairo_t *cr)    /* a saved report */
{
    screen *s = top();
    double h = H - TOP - 10, max = G.nview * 40 - h;
    if (s->scroll > max) s->scroll = max;
    if (s->scroll < 0) s->scroll = 0;
    cairo_save(cr);
    cairo_rectangle(cr, 0, TOP, W, h);
    cairo_clip(cr);
    for (int i = 0; i < G.nview; i++) {
        double y = TOP + i * 40 - s->scroll + 32;
        if (y < TOP - 10 || y > H + 40) continue;
        clip_text(cr, G80_FONT_REGULAR, 30, 40, y, W - 90, G.vline[i][0] == ' ' ? G80_COL_TEXT2 : G80_COL_TEXT, G.vline[i]);
    }
    cairo_restore(cr);
}

/* ---------------------------------------------------------------- callbacks */
static void draw(g80_app *a, cairo_t *cr, void *ud)
{
    screen *s = top();
    char t[100];
    (void)a; (void)ud;
    g80_fill_background(cr, W, H);
    build();
    switch (s->id) {
    case S_HOME:
        draw_top(cr, "Diagnostics");
        for (int i = 0; i < T_N; i++) {
            double x, y, w, h;
            tile_box(i, &x, &y, &w, &h);
            panel(cr, x, y, w, h, s->sel == i);
            icon(cr, i, x + 24, y + 24, G80_COL_FOCUS);
            g80_text(cr, G80_FONT_BOLD, 38, x + 100, y + 64, G80_COL_TEXT, TILE[i]);
            clip_text(cr, G80_FONT_REGULAR, 30, x + 24, y + 134, w - 40, G80_COL_TEXT2, TILE2[i]);
        }
        break;
    case S_DONGLE: draw_top(cr, "Dongle"); draw_dongle(cr); break;
    case S_SAVED: draw_top(cr, s->arg < G.nsaved ? G.saved[s->arg].name : "Dongle"); draw_rows(cr, TOP + 8, H - TOP - 16); break;
    case S_SEARCH: draw_top(cr, "Search"); draw_search(cr); break;
    case S_STEPS: snprintf(t, sizeof t, "%.60s", G.lname[0] && !G.step[4].state ? G.lname : G.demo || (G.step[4].state && !G.step[3].state) ? "Demo car" : G.lname); draw_top(cr, t); draw_steps(cr); break;
    case S_PIN: draw_top(cr, "PIN"); draw_pin(cr); break;
    case S_SCAN: {
        double y = TOP + 8;
        draw_top(cr, "Health scan");
        if (G.scanning || G.clearing) {
            snprintf(t, sizeof t, G.clearing && !G.scanning ? "Clearing: %s" : "Reading: %s", G.progtext);
            g80_text(cr, G80_FONT_REGULAR, 32, 40, y + 34, G80_COL_TEXT, t);
            bar(cr, 40, y + 54, W - 80, G.progn ? (double)G.prog / G.progn : 0);
            y += 80;
        } else if (G.scanned) {
            int there = 0;
            for (int i = 0; i < DG_NMOD; i++) there += G.mod[i].state == 1 || G.mod[i].state == 2;
            if (G.ndtc) snprintf(t, sizeof t, "%d fault code%s in %d modules", G.ndtc, G.ndtc > 1 ? "s" : "", there);
            else snprintf(t, sizeof t, "No fault codes in %d modules", there);
            g80_text(cr, G80_FONT_BOLD, 38, 40, y + 42, G.ndtc ? G80_COL_WARN : G80_COL_OK, t);
            y += 60;
        }
        draw_rows(cr, y, H - y - 8);
        break;
    }
    case S_MODULE: draw_top(cr, DG_MODULES[s->arg].name); draw_rows(cr, TOP + 8, H - TOP - 16); break;
    case S_CODE: draw_top(cr, "Fault code"); draw_code(cr); break;
    case S_CONFIRM:
        draw_top(cr, "Clear codes?");
        g80_text_box(cr, G80_FONT_REGULAR, 36, 30, 40, TOP + 10, W - 80, 230, G80_ALIGN_LEFT, G80_COL_TEXT,
                     "The report with the codes is saved first. A fault that is still there will come back.\nClearing engine codes also restarts the emissions self-tests, so do not do it just before an inspection.");
        draw_rows(cr, TOP + 270, H - TOP - 280);
        break;
    case S_LIVE: draw_top(cr, "Live data"); draw_rows(cr, TOP + 8, H - TOP - 16); break;
    case S_PAGE: draw_top(cr, DG_PAGE_NAME[s->arg]); draw_page(cr); break;
    case S_GRAPH: draw_top(cr, DG_SIGNALS[s->arg].name); draw_graph(cr); break;
    case S_TIRES: draw_top(cr, "Tires"); draw_tires(cr); break;
    case S_READY: case S_INFO: {
        double y = TOP + 8;
        draw_top(cr, s->id == S_READY ? "Emissions check" : "Vehicle");
        if ((s->id == S_READY ? G.ready : G.info) == 1) { spinner(cr, 66, y + 30, 20); g80_text(cr, G80_FONT_REGULAR, 34, 110, y + 42, G80_COL_TEXT2, s->id == S_READY ? "Asking the engine computer" : G.progtext[0] ? G.progtext : "Reading"); y += 72; }
        draw_rows(cr, y, H - y - 8);
        break;
    }
    case S_REPORTS: draw_top(cr, "Reports"); draw_rows(cr, TOP + 8, H - TOP - 16); break;
    case S_REPORT: draw_top(cr, G.vname); draw_text_lines(cr); break;
    case S_CHECK: draw_top(cr, "Car check"); draw_check(cr); break;
    case S_SETTINGS: draw_top(cr, "Settings"); draw_rows(cr, TOP + 8, H - TOP - 16); break;
    case S_ABOUT:
        draw_top(cr, "About");
        g80_text_box(cr, G80_FONT_REGULAR, 32, 26, 40, TOP + 10, W - 80, H - TOP - 30, G80_ALIGN_LEFT, G80_COL_TEXT,
                     "Diagnostics " DG_VERSION ". Not made or approved by Hyundai, Genesis or Mobis.\n"
                     "It reads. It changes nothing in the car except clearing fault codes when you say so. It cannot program modules, unlock them, or run "
                     "service routines such as the parking brake pad mode: no reliable description of those is public.\n"
                     "Genesis values: OBDb/Genesis-G80, CC BY-SA 4.0. Code texts: dtc-database by Wal33D, MIT licence. "
                     "A value can be wrong for your engine. Do not decide on safety by it alone.");
        break;
    default: break;
    }
    g80_safety_draw(&G.safety, cr);
}

static void move_sel(int d)
{
    screen *s = top();
    int n = G.nrow;
    if (s->id == S_REPORT) { s->scroll += d * 80; g80_redraw(G.a); return; }
    if (s->id == S_HOME) n = T_N;
    if (s->id == S_PAGE) n = page_count(s->arg);
    if (s->id == S_GRAPH) {
        int p = DG_SIGNALS[s->arg].page, k = 0;
        n = page_count(p);
        while (page_sig(p, k) != s->arg) k++;
        k = (k + d % n + n) % n;
        s->arg = page_sig(p, k);
        if (G.n > 1 && G.st[G.n - 2].id == S_PAGE) G.st[G.n - 2].sel = k;
        G.has[s->arg] = 0;
        enter();
        return;
    }
    if (s->id == S_PIN) {
        if (G.pinpos < 4) G.pin[G.pinpos] = ((G.pin[G.pinpos] + d) % 10 + 10) % 10;
        g80_redraw(G.a);
        return;
    }
    if (!n) return;
    s->sel += d;
    if (s->sel < 0) s->sel = 0;
    if (s->sel >= n) s->sel = n - 1;
    g80_redraw(G.a);
}

static void push(void)
{
    screen *s = top();
    if (s->id == S_HOME) tile_open(s->sel);
    else if (s->id == S_PAGE) open_screen(S_GRAPH, page_sig(s->arg, s->sel));
    else if (s->id == S_GRAPH || s->id == S_CODE || s->id == S_REPORT || s->id == S_ABOUT) back();
    else if (s->id == S_CHECK) { if (G.check >= 3) back(); }
    else if (s->id == S_PIN) { if (G.pinpos < 4) G.pinpos++; else pin_done(); g80_redraw(G.a); }
    else if (s->id == S_STEPS) {
        if (G.link == K_LINKED) close_steps();
        else if (G.link == K_NONE && G.failtext[0]) {       /* again: a known dongle connects, an unknown one is searched for */
            int k = 0;
            while (k < G.nsaved && strcmp(G.saved[k].name, G.lname)) k++;
            G.n--;
            if (k < G.nsaved) connect_saved(k);
            else if (top()->id == S_SEARCH) { G.nrow = 0; add(A_SEARCH, 1, "", NULL, NULL); act(0); }
            else enter();
        }
    } else act(s->sel);
}

static void on_key(g80_app *a, g80_key k, g80_keystate st, int n, void *ud)
{
    (void)ud;
    if (g80_safety_on_key(&G.safety, k, st, n)) return;
    if (st != G80_PRESS) return;
    build();
    screen *s = top();
    switch (k) {
    case G80_KEY_BACK: back(); break;
    case G80_KEY_JOG: move_sel(n); break;
    case G80_KEY_UP: move_sel(s->id == S_PIN ? 1 : s->id == S_HOME ? -3 : s->id == S_PAGE ? -2 : -1); break;
    case G80_KEY_DOWN: move_sel(s->id == S_PIN ? -1 : s->id == S_HOME ? 3 : s->id == S_PAGE ? 2 : 1); break;
    case G80_KEY_LEFT: if (s->id == S_PIN) { if (G.pinpos) G.pinpos--; g80_redraw(a); } else if (s->id == S_HOME || s->id == S_PAGE || s->id == S_GRAPH) move_sel(-1); break;
    case G80_KEY_RIGHT: if (s->id == S_PIN) { if (G.pinpos < 4) G.pinpos++; g80_redraw(a); } else if (s->id == S_HOME || s->id == S_PAGE || s->id == S_GRAPH) move_sel(1); break;
    case G80_KEY_PUSH: push(); break;
    default: break;
    }
}

static double list_top(void)
{
    screen *s = top();
    if (s->id == S_DONGLE && !G.nsaved && G.link != K_LINKED) return TOP + 226;
    if (s->id == S_CONFIRM) return TOP + 270;
    if (s->id == S_SCAN) return TOP + 8 + (G.scanning || G.clearing ? 80 : G.scanned ? 60 : 0);
    if ((s->id == S_READY && G.ready == 1) || (s->id == S_INFO && G.info == 1)) return TOP + 80;
    return s->id == S_SEARCH ? TOP : TOP + 8;
}

static void on_pointer(g80_app *a, g80_ptr kind, int x, int y, void *ud)
{
    (void)ud;
    if (g80_safety_on_pointer(&G.safety, kind, x, y)) return;
    screen *s = top();
    if (kind == G80_PTR_DOWN) { G.px = x; G.py = y; G.down = 1; G.dscroll = s->scroll; }
    else if (kind == G80_PTR_MOVE && G.down && s->id != S_HOME && s->id != S_PIN && s->id != S_GRAPH && s->id != S_TIRES) {
        if (abs(y - G.py) > 24) G.drag = 1;
        if (G.drag) { s->scroll = G.dscroll - (y - G.py); g80_redraw(a); }
    } else if (kind == G80_PTR_UP) {
        G.down = 0;
        if (G.drag && s->id != S_REPORT) {      /* the selection follows into view */
            build();
            double u = s->id == S_PAGE ? 54 : ROW, h = H - list_top() - 8;
            int lo = (int)ceil(s->scroll / u - 0.2), hi = (int)((s->scroll + h) / u) - 1;
            if (s->sel < lo) s->sel = lo;
            if (s->sel > hi && hi >= lo) s->sel = hi;
            move_sel(0);
        }
        G.drag = 0;
    }
}

static void on_tap(g80_app *a, int x, int y, void *ud)
{
    (void)ud;
    if (g80_safety_on_tap(&G.safety, x, y)) return;
    screen *s = top();
    build();
    if (s->id == S_HOME) {
        for (int i = 0; i < T_N; i++) { double bx, by, w, h; tile_box(i, &bx, &by, &w, &h); if (x >= bx && x < bx + w && y >= by && y < by + h) { s->sel = i; push(); return; } }
    } else if (s->id == S_PIN) {
        for (int i = 0; i < 5; i++) if (x >= 100 + i * 170 && x < 100 + i * 170 + (i < 4 ? 140 : 380) && y > TOP + 160 && y < TOP + 350) {
            if (i == 4) pin_done(); else { G.pinpos = i; move_sel(1); }
            return;
        }
    } else if (s->id == S_PAGE) {
        int k = (int)((y - TOP + s->scroll) / 108) * 2 + (x >= 640);
        if (y >= TOP && k < page_count(s->arg)) { s->sel = k; push(); }
    } else if (s->id == S_STEPS || s->id == S_CHECK) push();
    else if (s->id == S_GRAPH) move_sel(x < W / 2 ? -1 : 1);
    else if (y >= list_top() && G.nrow && !(s->id == S_SEARCH && x < 372)) {
        int k = (int)((y - list_top() + s->scroll) / ROW);
        if (k >= 0 && k < G.nrow) { s->sel = k; act(k); }
    }
    g80_redraw(a);
}

static void on_bg(g80_app *a, void *ud)     /* the phone gets its Bluetooth back at once */
{
    (void)a; (void)ud;
    if (G.demo) { send_order("stop"); return; }
    G.relink = G.link == K_LINKED;
    send_order("release");      /* the launcher does it by itself, too */
    G.link = K_NONE;
    G.scanning = G.clearing = G.searching = 0;
    if (G.check == 1) G.check = 4;
}

static void on_fg(g80_app *a, void *ud)
{
    (void)ud;
    if (G.demo && G.link == K_LINKED) { enter(); return; }
    int id = top()->id;
    if (id == S_SEARCH || id == S_STEPS || id == S_PIN) { back(); return; }
    if (G.relink && G.nsaved && needs_link(id) && id != S_CHECK) {
        G.want = id * 1000 + top()->arg + 1;
        if (id == S_READY) G.ready = 0;
        if (id == S_INFO) G.info = 0;
        G.n--;
        connect_saved(0);
    }
    G.relink = 0;
    g80_redraw(a);
}

static void on_bt(g80_app *a, const char *line, void *ud) { (void)a; (void)ud; send_order("bt\t%s", line); }

static void on_parked(g80_app *a, int parked, void *ud) { (void)ud; G.parked = parked; g80_safety_on_parked(&G.safety, parked); g80_redraw(a); }

static void on_quit(g80_app *a, void *ud)
{
    (void)a; (void)ud;
    if (G.fd >= 0) close(G.fd);     /* the engine says goodbye by itself */
    G.fd = -1;
}

int main(int argc, char **argv)
{
    /* the engine starts first: it must not hold the window, and it knows the data folder the way g80_save_path makes it */
    const char *d = getenv("G80_DATA_DIR"), *p = getenv("G80_APP_DIR");
    if (d && *d) snprintf(G.dir, sizeof G.dir, "%s", d);
    else snprintf(G.dir, sizeof G.dir, "%s/save", p && *p ? p : ".");
    G.fd = dg_engine_start(G.dir);
    G.a = g80_init(&argc, argv, "diag");
    if (!G.a) return 1;
    load();
    G.parked = g80_is_parked(G.a);
    g80_safety_style st = g80_safety_style_dark();
    g80_safety_init(&G.safety, G.a, "diag", &st);
    G.n = 1;
    g80_timer_add(G.a, 50, 50, 0, pump, NULL);
    g80_callbacks cb;
    memset(&cb, 0, sizeof cb);
    cb.on_draw = draw;
    cb.on_key = on_key;
    cb.on_pointer = on_pointer;
    cb.on_tap = on_tap;
    cb.on_fg = on_fg;
    cb.on_bg = on_bg;
    cb.on_quit = on_quit;
    cb.on_parked = on_parked;
    cb.on_bt = on_bt;
    return g80_run(G.a, &cb, NULL);
}
