/* dg_engine.c: the engine process. Orders come in as lines, results go out as lines; a new order ends the running one.
 *
 * in:  search | pair <inq> <addr> <name> <pin|auto> | connect <addr> <name> | usb | demo | release | forget <addr>
 *      bt <what the launcher says about Bluetooth> (never ends the running order)
 *      scan | clear <hdr|all> | live <page> | one <signal> | ready | info | check | stop
 * out: see send() calls; the app reads them in diag.c on_event() */
#include "dg_engine.h"
#include "dg_io.h"
#include "dg_signals.h"

#include <ctype.h>
#include <errno.h>
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <signal.h>
#include <stdarg.h>
#include <stdlib.h>
#include <string.h>
#include <sys/socket.h>
#include <sys/stat.h>
#include <sys/types.h>
#include <termios.h>
#include <time.h>
#include <unistd.h>

enum { L_NONE, L_BT, L_USB, L_DEMO };
static struct {
    int ctl, link, ufd, quit;
    char dir[400];
    char in[2048]; size_t nin;
    dg_bt bt;
    dg_io io;
    dg_elm elm;
    dg_sim sim; char simout[8192]; size_t nsim; uint64_t simat;
    int proto[DG_NMOD];         /* how each module answered in the last scan; 0 unknown, -1 silent */
    FILE *trace, *report; long traced; uint64_t t0, synced;
} E;

uint64_t dg_now(void)
{
    struct timespec t;
    clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000;
}

static int order_waits(void) { return E.quit || memchr(E.in, '\n', E.nin) != NULL; }

static void read_orders(int ms)
{
    struct pollfd p = { E.ctl, POLLIN, 0 };
    if (poll(&p, 1, ms) <= 0) return;
    ssize_t n = read(E.ctl, E.in + E.nin, sizeof E.in - 1 - E.nin);
    if (n > 0) E.nin += (size_t)n;
    else if (n == 0 || (errno != EINTR && errno != EAGAIN)) E.quit = 1;     /* the app is gone */
    for (char *l = E.in, *e; (e = memchr(l, '\n', E.nin - (size_t)(l - E.in)));) {      /* the launcher's lines are no orders */
        size_t k = (size_t)(e + 1 - l);
        if (strncmp(l, "bt\t", 3)) { l = e + 1; continue; }
        *e = 0;
        char t[300];
        snprintf(t, sizeof t, "%s", l + 3);
        memmove(l, e + 1, E.nin - (size_t)(e + 1 - E.in));
        E.nin -= k;
        dg_bt_event(&E.bt, t);
    }
}

void dg_events(int ms) { read_orders(ms); }

int dg_wait(int fd, int ms)
{
    for (uint64_t end = dg_now() + (uint64_t)ms;;) {        /* a line of the launcher does not end the wait */
        uint64_t now = dg_now();
        if (order_waits()) return DG_EABORT;
        struct pollfd p[2] = { { E.ctl, POLLIN, 0 }, { fd, POLLIN, 0 } };
        int r = poll(p, fd >= 0 ? 2 : 1, now < end ? (int)(end - now) : 0);
        if (r > 0 && p[0].revents) { read_orders(0); if (order_waits()) return DG_EABORT; }
        if (r > 0 && fd >= 0 && p[1].revents) return 1;
        if (r <= 0 || (fd < 0 && dg_now() >= end)) return 0;
    }
}

void dg_trace(const char *dir, const void *b, size_t n)
{
    if (!E.trace || E.traced > 4000000) return;
    const char *s = b;
    E.traced += fprintf(E.trace, "%7.2f %s ", (double)(dg_now() - E.t0) / 1000.0, dir);
    for (size_t i = 0; i < n; i++) if (s[i] != '\n' || i + 1 < n) fputc(s[i] == '\r' || s[i] == '\n' ? '|' : (unsigned char)s[i] < 32 ? '.' : s[i], E.trace);
    fputc('\n', E.trace);
    E.traced += (long)n + 1;
    uint64_t now = dg_now();        /* onto the card, not only to the kernel: the car cuts the power without asking. While data flows, now and then */
    if (E.link == L_NONE || now - E.synced > 2000) { fsync(fileno(E.trace)); E.synced = now; }
}

__attribute__((format(printf, 1, 2)))
static void out(const char *f, ...)     /* one line to the app; tabs separate */
{
    char b[1024];
    va_list v;
    va_start(v, f);
    int n = vsnprintf(b, sizeof b - 1, f, v);
    va_end(v);
    if (n < 0) return;
    if ((size_t)n > sizeof b - 2) n = (int)sizeof b - 2;
    b[n++] = '\n';
    for (int k = 0; k < n;) {
        ssize_t w = write(E.ctl, b + k, (size_t)(n - k));
        if (w > 0) { k += (int)w; continue; }
        if (w < 0 && (errno == EAGAIN || errno == EINTR)) { struct pollfd p = { E.ctl, POLLOUT, 0 }; if (poll(&p, 1, 2000) > 0) continue; }
        E.quit = 1;
        return;
    }
}

void dg_bt_say(const char *cmd) { dg_trace("bt>", cmd, strlen(cmd)); out("bt\t%s", cmd); }

/* ---------------------------------------------------------------- lines to a dongle */
static int fd_write(dg_io *io, const void *b, size_t n)
{
    const char *p = b;
    (void)io;
    while (n) {
        ssize_t w = write(E.ufd, p, n);
        if (w > 0) { p += w; n -= (size_t)w; }
        else if (w < 0 && (errno == EAGAIN || errno == EINTR)) { struct pollfd q = { E.ufd, POLLOUT, 0 }; if (poll(&q, 1, 2000) <= 0) return DG_ELOST; }
        else return DG_ELOST;
    }
    return 0;
}

static int fd_read(dg_io *io, void *b, size_t max, int ms)
{
    (void)io;
    int r = dg_wait(E.ufd, ms);
    if (r < 0) return r;
    if (r == 0) return DG_ETIME;
    ssize_t n = read(E.ufd, b, max);
    return n > 0 ? (int)n : n < 0 && (errno == EAGAIN || errno == EINTR) ? DG_ETIME : DG_ELOST;
}

static int sim_write(dg_io *io, const void *b, size_t n)
{
    (void)io;
    E.nsim += dg_sim_feed(&E.sim, b, n, E.simout + E.nsim, sizeof E.simout - E.nsim);
    E.simat = dg_now() + (getenv("G80_DIAG_FAST") ? 0 : 35);     /* about as fast as a good dongle */
    return 0;
}

static int sim_read(dg_io *io, void *b, size_t max, int ms)
{
    (void)io;
    uint64_t end = dg_now() + (uint64_t)ms;
    for (;;) {
        uint64_t now = dg_now();
        if (E.nsim && now >= E.simat) {
            size_t n = E.nsim < max ? E.nsim : max;
            memcpy(b, E.simout, n);
            memmove(E.simout, E.simout + n, E.nsim - n);
            E.nsim -= n;
            return (int)n;
        }
        if (now >= end) return DG_ETIME;
        uint64_t t = E.nsim ? E.simat - now : end - now;
        if (dg_wait(-1, t > 500 ? 500 : (int)t) == DG_EABORT) return DG_EABORT;
    }
}

/* ---------------------------------------------------------------- the link */
static void drop(void)
{
    if (E.link == L_USB && E.ufd >= 0) close(E.ufd);
    E.ufd = -1;
    dg_bt_close(&E.bt);
    E.bt.over = 0;
    E.link = L_NONE;
    if (E.trace) { fclose(E.trace); E.trace = NULL; }
}

/* A log of its own for each session with a dongle or a cable: session_001.txt and up, the last KEEP stay. (One file for all was overwritten by
 * the next try, and by the demo car, before anybody could read why the first one failed.) */
#define KEEP 20
static void trace_open(const char *name)
{
    char p[500];
    if (E.trace) fclose(E.trace);
    if (name) snprintf(p, sizeof p, "%s/%s", E.dir, name);
    else {
        glob_t g;
        int n = 0;
        memset(&g, 0, sizeof g);
        snprintf(p, sizeof p, "%s/session_[0-9]*.txt", E.dir);
        if (glob(p, 0, NULL, &g) == 0)
            for (size_t i = 0; i < g.gl_pathc; i++) { int k = atoi(strrchr(g.gl_pathv[i], '/') + 9); if (k > n) n = k; }
        n++;
        for (size_t i = 0; i < g.gl_pathc; i++) if (atoi(strrchr(g.gl_pathv[i], '/') + 9) <= n - KEEP) unlink(g.gl_pathv[i]);
        if (g.gl_pathv) globfree(&g);
        snprintf(p, sizeof p, "%s/session_%03d.txt", E.dir, n);
    }
    E.trace = fopen(p, "w");
    if (E.trace) {
        time_t t = time(NULL);
        char w[40];
        strftime(w, sizeof w, "%Y-%m-%d %H:%M:%S", localtime(&t));
        setvbuf(E.trace, NULL, _IOLBF, 0);
        fprintf(E.trace, "Diagnostics " DG_VERSION ", car clock %s\n", w);
        fsync(fileno(E.trace));
    }
    E.traced = 0;
    E.t0 = dg_now();
}

/* After any error: tells the app, and gives everything back when the link is gone. Returns 1 if r was an error. */
static int gone(int r)
{
    if (r != DG_ELOST) return r < 0 && r != DG_EDENY;
    const char *why = "link";
    if (E.link != L_USB && E.link != L_DEMO) {
        for (uint64_t end = dg_now() + 700; !E.bt.over && dg_now() < end;) dg_events(50);      /* the socket closes a moment before the word comes */
        if (!strcmp(E.bt.why, "call")) why = "call";
        if (!strcmp(E.bt.why, "idle")) why = "idle";
    }
    drop();
    out("lost\t%s", why);
    return 1;
}

static void fail(const char *code, const char *msg) { dg_trace("fail", msg, strlen(msg)); out("fail\t%s\t%s", code, msg); }

/* wait: the car has just started and its phone app is not there yet; it comes by itself */
static int bt_up(int wait)
{
    char err[160];
    uint64_t end = dg_now() + (uint64_t)wait;
    if (E.bt.state != DG_BT_NONE) return 0;
    if (E.link) drop();
    if (!E.trace) trace_open(NULL);
    out("busy\tPausing the phone's Bluetooth");
    int r;
    while ((r = dg_bt_open(&E.bt, err, sizeof err)) == DG_EIO && !strcmp(E.bt.why, "phone") && dg_now() < end) {
        out("busy\tThe car's Bluetooth is starting");
        if (dg_wait(-1, 2000) == DG_EABORT) { r = DG_EABORT; break; }
    }
    if (r == DG_OK) return 0;
    drop();
    if (r != DG_EABORT) fail("module", err);
    return -1;
}

static void hello(const char *name, const char *addr)   /* steps 4 and 5, for every kind of line */
{
    dg_msg m;
    out("step\t4\trun\tChecking the dongle");
    int r = dg_elm_open(&E.elm, &E.io);
    if (r != DG_OK) {
        if (gone(r)) { if (r == DG_ELOST) return; }
        out("step\t4\tfail\t");
        drop();
        if (r != DG_EABORT) fail("adapter", "It is connected, but it does not answer like an OBD dongle (ELM327).");
        return;
    }
    out("step\t4\tok\t%s", E.elm.adapter);
    out("step\t5\trun\tTalking to the car");
    r = dg_ask(&E.elm, 0x7E0, "0100", &m, DG_READ);
    if (r == 0) { dg_wait(-1, 400); r = dg_ask(&E.elm, 0x7E0, "0100", &m, DG_READ); }
    if (r < 0 && gone(r) && r == DG_ELOST) return;
    out("step\t5\t%s\t", r == 1 ? "ok" : "fail");
    memset(E.proto, 0, sizeof E.proto);
    out("linked\t%s\t%s\t%s\t%s\t%d", name, addr, E.elm.adapter, E.elm.volt, r == 1);
}

#define STILL_THERE "The car is still connected to a phone. Turn off Bluetooth on the phone, then try again."

/* The module refused, but it may not for long. 1011: a phone is connected; then it takes no other device, and only the person can change that. The
 * car's phone app must run while the phone goes, or it goes on believing in it: so the module is given back between two looks. 1004: it connects a
 * phone by itself. *end: when it is too late, set at the first refusal. 1 = ask again, 0 = not such a refusal, or too late, -1 = over, all said. */
static int may_pass(const char *w, uint64_t *end)
{
    int phone = !strcmp(w, "refused 1011");
    const char *s = getenv("G80_DIAG_PHONE_S");
    if (!phone && strcmp(w, "refused 1004")) return 0;
    if (!*end) *end = dg_now() + (uint64_t)(s ? atoi(s) : 180) * 1000;
    if (dg_now() > *end) return 0;
    const char *t = phone ? "Turn off Bluetooth on the phone that is connected to the car. This goes on by itself." : "The car is connecting to a phone. Please wait.";
    dg_trace("ask", t, strlen(t));
    out("ask\t%s", t);
    if (phone) dg_bt_close(&E.bt);
    if (dg_wait(-1, phone ? 6000 : 1000) == DG_EABORT) { drop(); return -1; }
    return bt_up(20000) ? -1 : 1;
}

static void serial_link(const char *addr, const char *name, int known)
{
    char w[160] = "";
    int r, k = 0;
    uint64_t end = 0;
    if (!known) {
        out("step\t2\trun\tLooking for its serial line");
        r = dg_bt_has_serial(&E.bt, addr);
        if (r == DG_ELOST) { gone(r); return; }
        if (r == DG_EABORT) { drop(); return; }
        if (r == 0) { out("step\t2\tfail\t"); drop(); fail("noserial", "This device has no serial line, so it cannot be used here. A dongle for Android or Windows is the right kind."); return; }
    }
    out("step\t2\tok\t");
    out("step\t3\trun\tConnecting");
    do {
        r = dg_bt_connect(&E.bt, addr, w, sizeof w);
        if (r != DG_OK && r != DG_ELOST && r != DG_EABORT && (k = may_pass(w, &end)) < 0) return;
    } while (r != DG_OK && k > 0 && r != DG_ELOST && r != DG_EABORT);
    if (r != DG_OK) {
        char t[300];
        if (r == DG_ELOST) { gone(r); return; }
        if (!strcmp(w, "refused 1011")) {
            out("step\t3\tfail\t");
            drop();
            fail("other", STILL_THERE);
            return;
        }
        if (!strcmp(w, "unknown")) { out("step\t1\tfail\t"); drop(); fail("unknown", "The car does not know this dongle any more. Search for it again."); return; }
        out("step\t3\tfail\t");
        drop();
        if (r == DG_EABORT) return;
        snprintf(t, sizeof t, "No connection (%s). Unplug the dongle, plug it in again.", w[0] ? w : "timeout");
        fail("connect", t);
        return;
    }
    out("step\t3\tok\t");
    E.link = L_BT;
    E.ufd = E.bt.fd;
    E.io = (dg_io){ fd_write, fd_read, NULL };
    hello(name, addr);
}

static void on_found(const dg_btdev *d)
{
    if (d->likely) dg_trace("found", d->name, strlen(d->name));     /* other people's devices are not named in the log */
    out("dev\t0\t%s\t%d\t%d\t%s", d->addr, d->likely, d->cod, d->name);
}
static void on_code(const char *c) { out("code\t%s", c); }

#define ROUND_S 12
#define SEARCH_MS 600000     /* then the person has walked away: the phone is paused all this time */

/* Looks around again and again, until the person picks one or leaves: a dongle may be plugged in late, or be busy with a phone. */
static void do_search(void)
{
    if (bt_up(90000)) return;
    out("searching");
    int r = dg_bt_known(&E.bt, on_found);
    uint64_t end = dg_now() + SEARCH_MS;
    for (int round = 1, bad = 0, why = 0;; round++) {
        if (r == DG_ELOST) { gone(r); return; }
        if (r == DG_EABORT) return;
        if (dg_now() > end) { out("devend"); return; }
        uint64_t t = dg_now();
        r = dg_bt_search(&E.bt, ROUND_S, "", on_found, &why);
        if (r == DG_ELOST || r == DG_EABORT) continue;
        bad = r == DG_OK ? 0 : bad + 1;
        out("looked\t%d\t%d\t%d", round, bad, why);
        while (r != DG_EABORT && E.bt.state != DG_BT_NONE && dg_now() < t + 1500) r = dg_wait(-1, 200);     /* a module that answers at once: no hurry */
        if (E.bt.state == DG_BT_NONE) r = DG_ELOST;
    }
}

/* The module pairs only with what its last search has found. The person may have picked one of an earlier round: look until it is there again. */
static int pair_now(const char *addr, const char *pin, char *w, size_t max)
{
    int r = dg_bt_pair(&E.bt, addr, pin, on_code, w, max);
    for (uint64_t end = dg_now() + 90000; r == DG_OK && !strcmp(w, "unknown") && dg_now() < end;) {
        out("step\t1\trun\tLooking for it again");
        uint64_t t = dg_now();
        r = dg_bt_search(&E.bt, ROUND_S, addr, on_found, NULL);
        if (r == DG_EIO || r == DG_ETIME) r = DG_OK;
        while (r == DG_OK && dg_now() < t + 1000) { r = dg_wait(-1, 200); if (E.bt.state == DG_BT_NONE) r = DG_ELOST; }
        if (r == DG_OK) r = dg_bt_pair(&E.bt, addr, pin, on_code, w, max);
    }
    return r;
}

static void do_pair(const char *addr, const char *name, const char *pin)
{
    char w[60] = "";
    uint64_t end = 0;
    if (bt_up(0)) return;
    out("step\t1\trun\tPairing");
    for (int k = 1; k > 0;) {
        int r = pair_now(addr, pin, w, sizeof w);
        if (r == DG_ELOST) { gone(r); return; }
        if (r == DG_EABORT) { drop(); return; }
        k = may_pass(w, &end);
        if (k < 0) return;
    }
    if (strcmp(w, "ok")) {
        out("step\t1\tfail\t");
        if (!strcmp(w, "pin")) { out("pin\t0\t%s\t%s", addr, name); return; }
        drop();
        if (!strcmp(w, "full")) fail("full", "The car already knows five Bluetooth devices. Delete one in the car's Bluetooth settings, then try again.");
        else if (!strcmp(w, "unknown")) fail("pair", "The dongle is not there any more. Unplug it, plug it in again.");
        else if (!strcmp(w, "refused 1011")) fail("other", STILL_THERE);
        else if (!strcmp(w, "timeout")) fail("pair", "The dongle does not answer. Turn off Bluetooth on every phone that uses it. Unplug it, wait 5 seconds, plug it in again.");
        else fail("pair", "Pairing did not work. Unplug the dongle, plug it in again.");
        return;
    }
    out("step\t1\tok\t");
    out("paired\t%s\t%s", addr, name);
    serial_link(addr, name, 0);
}

static void do_connect(const char *addr, const char *name)
{
    if (bt_up(90000)) return;
    out("step\t1\tok\t");
    serial_link(addr, name, 1);
}

static void do_forget(const char *addr)
{
    int had = E.bt.state != DG_BT_NONE;
    if (bt_up(0)) return;
    dg_bt_forget(&E.bt, addr);
    if (!had) drop();
    out("forgot\t%s", addr);
}

static void do_usb(void)
{
    static const struct { speed_t s; const char *n; } B[] = { { B115200, "115200" }, { B38400, "38400" }, { B9600, "9600" } };
    const char *t = getenv("G80_DIAG_USB");
    glob_t g;
    drop();
    trace_open(NULL);
    memset(&g, 0, sizeof g);
    if (!t && glob("/dev/ttyUSB*", 0, NULL, &g) == 0 && g.gl_pathc) t = g.gl_pathv[0];
    out("step\t3\trun\tOpening the USB cable");
    E.ufd = t ? open(t, O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC) : -1;
    if (!g.gl_pathv) memset(&g, 0, sizeof g);
    if (E.ufd < 0) { if (g.gl_pathc) globfree(&g); fail("usb", "No USB OBD cable found. The car knows FTDI cables only."); return; }
    if (g.gl_pathc) globfree(&g);
    E.link = L_USB;
    E.io = (dg_io){ fd_write, fd_read, NULL };
    for (size_t i = 0; i < sizeof B / sizeof B[0]; i++) {
        struct termios o;
        if (tcgetattr(E.ufd, &o) == 0) { cfmakeraw(&o); o.c_cflag |= CLOCAL | CREAD; cfsetispeed(&o, B[i].s); cfsetospeed(&o, B[i].s); tcsetattr(E.ufd, TCSANOW, &o); }
        tcflush(E.ufd, TCIOFLUSH);
        char b[64];
        if (E.io.write(&E.io, "ATI\r", 4)) break;
        for (int k = 0; k < 4; k++) {
            int r = E.io.read(&E.io, b, sizeof b, 400);
            if (r == DG_EABORT) { drop(); return; }
            if (r > 0 && memchr(b, '>', (size_t)r)) { out("step\t3\tok\t"); hello("USB cable", "usb"); return; }
        }
    }
    drop();
    fail("usb", "The USB cable does not answer.");
}

static void do_demo(void)
{
    drop();
    trace_open("last_demo.txt");
    dg_sim_init(&E.sim);
    E.sim.engine = getenv("G80_DIAG_ENGINE") != NULL;
    E.nsim = 0;
    E.link = L_DEMO;
    E.io = (dg_io){ sim_write, sim_read, NULL };
    hello("Demo car", "demo");
}

/* ---------------------------------------------------------------- the car */
static int ask(int hdr, const char *req, dg_msg *m, int mode)
{
    if (!E.link) return DG_ELOST;
    int r = dg_ask(&E.elm, hdr, req, m, mode);
    if (E.report && r >= 0) {
        fprintf(E.report, "%03X %-8s %s", (unsigned)hdr, req, r ? "" : m->error ? "error" : m->pending ? "busy" : "-");
        for (size_t i = 0; r && i < m->n; i++) fprintf(E.report, "%02X", m->d[i]);
        fputc('\n', E.report);
    }
    return r;
}

/* One module, in the way of the car's own scanner: UDS 19 02 (0D powertrain, 0C the others), else KWP 18 00 FF 00. No sessions. */
static int scan_module(int i)       /* 0, or an error that ends the scan */
{
    const dg_module *o = &DG_MODULES[i];
    dg_msg m;
    dg_dtc t[64];
    int n = -1, r, spoke = 0, k = 0;
    r = ask(o->hdr, o->pt ? "19020D" : "19020C", &m, DG_READ);
    if (r == 0 && (o->pt || E.proto[i] > 0)) r = ask(o->hdr, o->pt ? "19020D" : "19020C", &m, DG_READ);
    /* the body computers of a 2017 car know the service, but not this mask (7F 19 31). The cluster offers 09. */
    for (int j = 0; j < 2 && r == 1 && m.n >= 3 && m.d[0] == 0x7F && m.d[2] == 0x31; j++) r = ask(o->hdr, j ? "190208" : "190209", &m, DG_READ);
    if (r < 0) return r;
    if (r == 1) { spoke = 1; n = dg_dtcs(m.d, m.n, o->hdr, t, 64); if (n >= 0) E.proto[i] = DG_DTC_UDS; }
    if (n < 0) {
        if ((r = ask(o->hdr, "1800FF00", &m, DG_READ)) < 0) return r;
        if (r == 1) { spoke = 1; n = dg_dtcs(m.d, m.n, o->hdr, t, 64); if (n >= 0) E.proto[i] = DG_DTC_KWP; }
    }
    if (n > 0) k = n;
    if (o->pt) {
        static const char *const Q[] = { "03", "07", "0A" };
        for (int j = 0; j < 3; j++) {
            dg_dtc u[32];
            if ((r = ask(o->hdr, Q[j], &m, DG_READ)) < 0) return r;
            if (r != 1) continue;
            spoke = 1;
            int c = dg_dtcs(m.d, m.n, o->hdr, u, 32);
            if (c < 0) continue;
            if (n < 0) { n = 0; E.proto[i] = DG_DTC_OBD; }
            for (int a = 0; a < c; a++) {
                int b = 0;
                while (b < k && strncmp(t[b].code, u[a].code, 5)) b++;
                if (b < k) t[b].flags |= u[a].flags;
                else if (k < 64) t[k++] = u[a];
            }
        }
    }
    for (int a = 0; a < k; a++) out("dtc\t%d\t%s\t%d\t%d\t%d", i, t[a].code, t[a].status, t[a].flags, t[a].proto);
    if (!spoke) E.proto[i] = -1;
    out("mod\t%d\t%s\t%d", i, n >= 0 ? "ok" : spoke ? "nocodes" : "silent", k);
    return 0;
}

static void do_scan(int only)
{
    for (int i = 0; i < DG_NMOD; i++) {
        if (only >= 0 && i != only) continue;
        out("prog\t%d\t%d\t%s", i, DG_NMOD, DG_MODULES[i].name);
        out("start\t%d", i);
        int r = scan_module(i);
        if (r < 0) { if (r == DG_ETIME || r == DG_EIO) { out("mod\t%d\terror\t0", i); continue; } if (!gone(r) || r == DG_EABORT) out("scanend\t0"); return; }
    }
    out("scanend\t1");
}

static int still(void)      /* 1: ignition on, engine off, car not moving; 0 no; < 0 error */
{
    dg_msg m;
    int r = ask(0x7E0, "010C", &m, DG_READ);
    if (r != 1 || m.n < 4 || m.d[0] != 0x41) return r < 0 ? r : 0;
    int rpm = m.d[2] << 8 | m.d[3];
    r = ask(0x7E0, "010D", &m, DG_READ);
    if (r != 1 || m.n < 3 || m.d[0] != 0x41) return r < 0 ? r : 0;
    return rpm == 0 && m.d[2] == 0;
}

/* The button that stops the engine switches the ignition off, too: for some seconds the engine computer still answers, with 0 rpm, and
 * then every module goes silent (car, 2026-12-30). So "ignition on, engine off" counts only when it lasts. */
static int lasting(void)
{
    for (uint64_t end = dg_now() + (E.link == L_DEMO ? 3000 : 15000);;) {
        int r = still();
        if (r != 1) return r == DG_ETIME || r == DG_EIO ? 0 : r;
        uint64_t now = dg_now();
        if (now >= end) return 1;
        out("hold\t%d", (int)((end - now + 999) / 1000));
        if (dg_wait(-1, 900) == DG_EABORT) return DG_EABORT;
    }
}

static void do_clear(int only)
{
    dg_msg m;
    int r = still();
    if (r < 0) { if (!gone(r)) return; if (r != DG_ELOST) fail("clear", "The car did not answer. Nothing was cleared."); return; }
    if (!r) { fail("clear", "Codes can be cleared only with the ignition on and the engine off. Nothing was cleared."); return; }
    int obd = 0;
    for (int i = 0; i < DG_NMOD; i++) {
        if ((only >= 0 && i != only) || E.proto[i] <= 0) continue;
        const dg_module *o = &DG_MODULES[i];
        out("prog\t%d\t%d\t%s", i, DG_NMOD, o->name);
        r = ask(o->hdr, o->pt ? "04" : E.proto[i] == DG_DTC_KWP ? "14FF00" : "14FFFFFF", &m, DG_CLEAR);
        if (r < 0) { if (r == DG_ETIME || r == DG_EIO) { out("clr\t%d\t0\tno answer", i); continue; } gone(r); return; }
        int ok = r == 1 && m.d[0] != 0x7F;
        out("clr\t%d\t%d\t%s", i, ok, ok ? "" : r == 1 ? dg_nrc(m.d[2]) : "no answer");
        obd |= o->pt;
    }
    if (dg_wait(-1, 1500) == DG_EABORT) return;     /* modules need a moment to test again */
    out("clearend\t%d", obd);
    do_scan(only);
}

/* live values: the requests of one page (or of one value) in turn, until the next order */
static void do_live(int page, int one)
{
    int dead[DG_NSIG], ask_at[DG_NSIG], n = 0;
    dg_msg m;
    memset(dead, 0, sizeof dead);
    for (int i = 0; i < DG_NSIG; i++) {
        const dg_signal *s = &DG_SIGNALS[i];
        if (one >= 0 ? i != one : s->page != page) continue;
        int k = 0;
        while (k < n && (DG_SIGNALS[ask_at[k]].hdr != s->hdr || strcmp(DG_SIGNALS[ask_at[k]].req, s->req))) k++;
        if (k == n) ask_at[n++] = i;
    }
    for (int round = 0;; round++) {
        int alive = 0;
        for (int k = 0; k < n; k++) {
            const dg_signal *q = &DG_SIGNALS[ask_at[k]];
            if (dead[k] >= 2 && round % 20) continue;       /* not there: ask again only now and then */
            int r = ask(q->hdr, q->req, &m, DG_READ);
            if (r < 0 && r != DG_ETIME && r != DG_EIO) { gone(r); return; }
            int good = 0;
            for (int i = 0; i < DG_NSIG; i++) {
                const dg_signal *s = &DG_SIGNALS[i];
                double v;
                if (s->hdr != q->hdr || strcmp(s->req, q->req) || (one >= 0 ? i != one : s->page != page)) continue;
                if (r == 1 && dg_value(s, m.d, m.n, &v)) { out("v\t%d\t%.6g", i, v); good = 1; }
                else out("n\t%d", i);
            }
            dead[k] = r == 1 && m.d[0] != 0x7F ? 0 : dead[k] + 1;
            alive |= dead[k] < 2;
            (void)good;
        }
        out("round\t%d", round);
        if (dg_wait(-1, alive ? (one >= 0 ? 20 : 60) : 1500) == DG_EABORT) return;
    }
}

static int number(int hdr, const char *req, int bytes, int *v)      /* 1 and the number after SID + PID */
{
    dg_msg m;
    int r = ask(hdr, req, &m, DG_READ), h = !strncmp(req, "02", 2) ? 3 : 2;
    if (r != 1) return r;
    if (m.d[0] == 0x7F || m.n < (size_t)(h + bytes)) return 0;
    *v = 0;
    for (int i = 0; i < bytes; i++) *v = *v << 8 | m.d[h + i];
    return 1;
}

static int do_ready(void)
{
    static const char *const CONT[] = { "Misfire", "Fuel system", "Components" };
    static const char *const MON[] = { "Catalyst", "Heated catalyst", "Evaporative system", "Secondary air", NULL, "Oxygen sensors", "Oxygen sensor heaters", "EGR / variable valves" };
    static const struct { const char *req, *name; int bytes; } K[] = { { "0121", "mil_km", 2 }, { "0131", "clr_km", 2 }, { "0130", "warmups", 1 } };
    dg_msg m;
    int v, r = ask(0x7E0, "0101", &m, DG_READ);
    if (r < 0) return r;
    if (r != 1 || m.n < 6 || m.d[0] != 0x41) { out("readyend\t0"); return 0; }
    const uint8_t *d = m.d + 2;
    out("mil\t%d\t%d", d[0] >> 7, d[0] & 127);
    for (int i = 0; i < 3; i++) if (d[1] >> i & 1) out("mon\t%s\t%d", CONT[i], !(d[1] >> (i + 4) & 1));
    for (int i = 0; i < 8; i++) if (MON[i] && (d[2] >> i & 1)) out("mon\t%s\t%d", MON[i], !(d[3] >> i & 1));
    for (int i = 0; i < 3; i++) {
        if ((r = number(0x7E0, K[i].req, K[i].bytes, &v)) < 0) return r;
        if (r) out("kv\t%s\t%d", K[i].name, v);
    }
    /* freeze frame 0: what the engine was doing when the first emissions code was stored */
    if ((r = number(0x7E0, "020200", 2, &v)) < 0) return r;
    if (r && v) {
        static const struct { const char *req; int bytes, mul, div, add; dg_unit u; const char *name; } F[] = {
            { "020C00", 2, 1, 4, 0, DG_U_RPM, "Engine speed" }, { "020D00", 1, 1, 1, 0, DG_U_KMH, "Vehicle speed" },
            { "020500", 1, 1, 1, -40, DG_U_C, "Coolant" }, { "020400", 1, 100, 255, 0, DG_U_PCT, "Engine load" } };
        char c[6];
        dg_dtc_name(v >> 8, v & 255, c);
        out("frz\t%s", c);
        for (size_t i = 0; i < 4; i++) {
            if ((r = number(0x7E0, F[i].req, F[i].bytes, &v)) < 0) return r;
            if (r) out("frv\t%s\t%d\t%.4g", F[i].name, (int)F[i].u, (double)v * F[i].mul / F[i].div + F[i].add);
        }
    }
    out("readyend\t1");
    return 0;
}

static void ascii(const uint8_t *d, size_t n, char *o, size_t max)    /* the readable part, spaces kept single */
{
    size_t k = 0;
    for (size_t i = 0; i < n && k + 1 < max; i++) {
        int c = d[i] > 32 && d[i] < 127 ? d[i] : ' ';
        if (c == ' ' && (!k || o[k - 1] == ' ')) continue;
        o[k++] = (char)c;
    }
    while (k && o[k - 1] == ' ') k--;
    o[k] = 0;
}

static int do_info(void)
{
    static const struct { const char *req, *key; } V[] = { { "0902", "VIN" }, { "0904", "Engine software" }, { "0906", "Software check number" } };
    dg_msg m;
    char t[128];
    int r;
    for (size_t i = 0; i < 3; i++) {
        if ((r = ask(0x7E0, V[i].req, &m, DG_READ)) < 0) return r;
        if (r != 1 || m.d[0] == 0x7F || m.n < 4) continue;
        if (i == 2) { t[0] = 0; for (size_t j = 3; j < m.n && j < 7; j++) snprintf(t + strlen(t), 4, "%02X", m.d[j]); }
        else ascii(m.d + 3, m.n - 3, t, sizeof t);
        if (t[0]) out("id\t-1\t%s\t%s", V[i].key, t);
    }
    for (int i = 0; i < DG_NMOD; i++) {
        static const char *const Q[] = { "22F100", "22F187", "22F195" };
        static const char *const N[] = { "Version", "Part number", "Software" };
        if (E.proto[i] < 0) continue;
        out("prog\t%d\t%d\t%s", i, DG_NMOD, DG_MODULES[i].name);
        int any = 0;
        for (int j = 0; j < 3; j++) {
            r = ask(DG_MODULES[i].hdr, Q[j], &m, DG_READ);
            if (r == DG_ETIME || r == DG_EIO) break;
            if (r < 0) return r;
            if (r == 0 && !any) break;
            any = 1;
            if (r != 1 || m.d[0] == 0x7F || m.n < 4) continue;
            ascii(m.d + 3, m.n - 3, t, sizeof t);
            if (strlen(t) > 2) out("id\t%d\t%s\t%s", i, N[j], t);
        }
        if (any) out("there\t%d", i);
    }
    out("infoend");
    return 0;
}

/* The car check: everything this app can read, once, into one file, plus which addresses answer. Reading only. */
static void do_check(void)
{
    static const char *const IDS[] = { "22F100", "22F110", "22F187", "22F188", "22F18B", "22F18C", "22F191", "22F193", "22F195", "22F1A0", "1A80", "1A87", "2100", "2101", "2102", "2103", "2104", "2105", "2106" };
    char p[500], name[40];
    dg_msg m;
    int r = lasting(), alive[128], n = 0, off = 0;
    if (r < 0) { gone(r); return; }
    if (!r) { fail("check", "The car check needs the ignition on and the engine off."); return; }
    for (int i = 1; i < 1000; i++) {
        snprintf(name, sizeof name, "car_check_%03d.txt", i);
        snprintf(p, sizeof p, "%s/%s", E.dir, name);
        if (access(p, F_OK) != 0) break;
    }
    E.report = fopen(p, "w");
    if (!E.report) { fail("check", "The report cannot be written to the card."); return; }
    fprintf(E.report, "Diagnostics car check. Module, request, answer (- none). Dongle: %s, %s V\n", E.elm.adapter, E.elm.volt);
#define STEP(k, t) do { fprintf(E.report, "\n== %s\n", t); fflush(E.report); out("chk\t%d\t%s", k, t); } while (0)
#define AWAKE() do { TRY(still()); if (r != 1) { off = 1; goto end; } } while (0)      /* silence means "not there" only with the ignition on */
#define TRY(x) do { r = (x); if (r < 0 && r != DG_ETIME && r != DG_EIO) goto end; } while (0)
    STEP(1, "Fault codes in every module");
    for (int i = 0; i < DG_NMOD; i++) { out("prog\t%d\t%d\t%s", i, DG_NMOD, DG_MODULES[i].name); out("start\t%d", i); TRY(scan_module(i)); }
    STEP(2, "Vehicle and module versions");
    TRY(do_info());
    TRY(do_ready());
    STEP(3, "All live values");
    for (int i = 0; i < DG_NSIG; i++) {
        int k = 0;
        while (k < i && (DG_SIGNALS[k].hdr != DG_SIGNALS[i].hdr || strcmp(DG_SIGNALS[k].req, DG_SIGNALS[i].req))) k++;
        out("prog\t%d\t%d\t%s", i, DG_NSIG, DG_PAGE_NAME[DG_SIGNALS[i].page]);
        if (k == i) TRY(ask(DG_SIGNALS[i].hdr, DG_SIGNALS[i].req, &m, DG_READ));
    }
    AWAKE();
    STEP(4, "Looking for more modules");
    for (int h = 0x700; h < 0x7F8; h++) {
        if (h & 8) continue;        /* those are the answers' ids */
        out("prog\t%d\t%d\t%03X", h - 0x700, 0xF8, (unsigned)h);
        TRY(ask(h, "3E00", &m, DG_READ));
        if (r == 1) alive[n++] = h;
    }
    STEP(5, "Versions of all modules found");
    for (int i = 0; i < n; i++)
        for (size_t j = 0; j < sizeof IDS / sizeof IDS[0]; j++) {
            out("prog\t%d\t%d\t%03X", i, n, (unsigned)alive[i]);
            TRY(ask(alive[i], IDS[j], &m, DG_READ));
        }
    AWAKE();
    fprintf(E.report, "\n== Complete: %d modules answered\n", n);
    r = 0;
end:
    if (off) fprintf(E.report, "\n== Stopped: the ignition went off, or the engine was started. A - above may only mean that.\n");
    if (r < 0) fprintf(E.report, "\n== Stopped (%d)\n", r);
    fflush(E.report);
    fsync(fileno(E.report));
    fclose(E.report);
    E.report = NULL;
    if (r < 0 && r != DG_ETIME && r != DG_EIO) { if (r == DG_EABORT || !gone(r)) out("checkend\t0\t%d\t%s", n, name); return; }
    out("checkend\t%d\t%d\t%s", !off, n, name);
}

/* ---------------------------------------------------------------- orders */
static void order(char *l)
{
    char *f[6] = { l, "", "", "", "", "" };
    int n = 1, r = 0;
    for (char *p = l; *p && n < 6; p++) if (*p == '\t') { *p = 0; f[n++] = p + 1; }
    if (!strcmp(f[0], "search")) do_search();
    else if (!strcmp(f[0], "pair")) do_pair(f[2], f[3], f[4]);
    else if (!strcmp(f[0], "connect")) do_connect(f[1], f[2]);
    else if (!strcmp(f[0], "forget")) do_forget(f[1]);
    else if (!strcmp(f[0], "usb")) do_usb();
    else if (!strcmp(f[0], "demo")) do_demo();
    else if (!strcmp(f[0], "release")) { drop(); out("released"); }
    else if (!strcmp(f[0], "stop")) out("stopped");
    else if (!E.link) out("lost\tlink");
    else if (!strcmp(f[0], "scan")) do_scan(f[1][0] ? atoi(f[1]) : -1);
    else if (!strcmp(f[0], "clear")) do_clear(strcmp(f[1], "all") ? atoi(f[1]) : -1);
    else if (!strcmp(f[0], "live")) do_live(atoi(f[1]), -1);
    else if (!strcmp(f[0], "one")) do_live(-1, atoi(f[1]));
    else if (!strcmp(f[0], "ready")) r = do_ready();
    else if (!strcmp(f[0], "info")) r = do_info();
    else if (!strcmp(f[0], "check")) do_check();
    if (r < 0 && !(r == DG_EABORT) && !(gone(r) && r == DG_ELOST)) fail("car", "The car did not answer.");
}

static void engine(void)
{
    while (!E.quit) {
        char *e = memchr(E.in, '\n', E.nin);
        if (e) {
            char l[512];
            size_t k = (size_t)(e - E.in);
            snprintf(l, sizeof l, "%.*s", (int)k, E.in);
            memmove(E.in, e + 1, E.nin - k - 1);
            E.nin -= k + 1;
            order(l);
            continue;
        }
        if (E.nin >= sizeof E.in - 1) E.nin = 0;
        if (E.bt.over) gone(DG_ELOST);      /* a call, the dongle is gone, nobody has done anything for a while */
        read_orders(1000);
    }
    drop();
}

int dg_engine_start(const char *dir)
{
    int s[2];
    if (socketpair(AF_UNIX, SOCK_STREAM, 0, s) != 0) return -1;
    for (int i = 0; i < 2; i++) {       /* not number 3, when that is free (no launcher): the SDK takes a socket there for the launcher's, and eats what comes */
        int h = fcntl(s[i], F_DUPFD, 10);
        if (h < 0) { close(s[0]); close(s[1]); return -1; }
        close(s[i]);
        s[i] = h;
    }
    pid_t k = fork();
    if (k < 0) { close(s[0]); close(s[1]); return -1; }
    if (k == 0) {
        signal(SIGPIPE, SIG_IGN);
        close(s[0]);
        close(3);                      /* the launcher's line belongs to the app */
        memset(&E, 0, sizeof E);
        E.ctl = s[1];
        E.ufd = -1;
        E.bt.fd = -1;
        fcntl(E.ctl, F_SETFD, FD_CLOEXEC);
        snprintf(E.dir, sizeof E.dir, "%s", dir);
        mkdir(E.dir, 0755);
        engine();
        _exit(0);
    }
    close(s[1]);
    fcntl(s[0], F_SETFD, FD_CLOEXEC);
    fcntl(s[0], F_SETFL, O_NONBLOCK);
    return s[0];
}
