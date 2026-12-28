/* dg_bt.c: a serial link to the dongle through the head unit's own Bluetooth module (LGIT BC8311).
 *
 * The module takes AT commands on /dev/ttyPCH0, which the factory phone app (AppBtPhone) holds open. Two readers would steal bytes
 * from each other, so the phone app is paused while we use the line. It must never stay paused:
 *   - a guardian process holds it, and lets go when the engine ends for any reason or is silent for 20 s;
 *   - the engine gives the line back when the app leaves the screen, a call comes in, or the link is lost;
 *   - every start of the engine wakes a phone app that is found paused.
 * We never change the settings of the line, the module, or any other paired device. Commands and formats: docs/BLUETOOTH.md. */
#include "dg_io.h"

#include <ctype.h>
#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <poll.h>
#include <signal.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/ioctl.h>
#ifdef __linux__
#include <sys/ptrace.h>
#endif
#include <sys/stat.h>
#include <sys/types.h>
#include <sys/wait.h>
#include <unistd.h>

#define SPP 32      /* the module's service bit for the standard serial port (0x1101) */
#define MAXPAIR 5   /* P0..P4 */

/* ---------------------------------------------------------------- the phone app */
static char proc_state(long pid)
{
    char p[64], b[512];
    snprintf(p, sizeof p, "/proc/%ld/stat", pid);
    int f = open(p, O_RDONLY);
    if (f < 0) return 0;
    ssize_t n = read(f, b, sizeof b - 1);
    close(f);
    if (n <= 0) return 0;
    b[n] = 0;
    char *q = strrchr(b, ')');
    return q && q[1] ? q[2] : 0;
}

static long find_phone(void)
{
    const char *t = getenv("G80_DIAG_PHONE_PID");   /* tests */
    if (t) return atol(t);
    DIR *d = opendir("/proc");
    long pid = 0;
    if (!d) return 0;
    for (struct dirent *e; !pid && (e = readdir(d));) {
        if (!isdigit((unsigned char)e->d_name[0])) continue;
        char p[300], c[32] = "";
        snprintf(p, sizeof p, "/proc/%s/comm", e->d_name);
        int f = open(p, O_RDONLY);
        if (f < 0) continue;
        ssize_t n = read(f, c, sizeof c - 1);
        close(f);
        if (n > 0) c[strcspn(c, "\n")] = 0;
        if (!strcmp(c, "AppBtPhone")) pid = atol(e->d_name);
    }
    closedir(d);
    return pid;
}

void dg_bt_rescue(void)
{
    long p = find_phone();
    if (p > 1 && (proc_state(p) == 'T' || getenv("G80_DIAG_PHONE_PID"))) kill((pid_t)p, SIGCONT);
}

/* Holding the phone app. AppBtPhone treats every signal it can catch as a crash, SIGCONT too: it writes a log line and ends, and the
 * car starts it again. So it is not stopped with SIGSTOP but held with ptrace, thread by thread, and let go without any signal.
 * (macOS, for the tests: plain signals.) */
#ifdef __linux__
#define MAXTHREAD 128
static struct { pid_t t[MAXTHREAD]; int n; } held;

static int stopped(pid_t t, int ms)     /* waits until an attached thread has stopped; other signals on their way are passed on */
{
    for (int st; ms > 0; ms -= 5) {
        pid_t r = waitpid(t, &st, __WALL | WNOHANG);
        if (r < 0 || (r == t && !WIFSTOPPED(st))) return -1;       /* it ended */
        if (r == t && WSTOPSIG(st) == SIGSTOP) return 0;
        if (r == t) ptrace(PTRACE_CONT, t, NULL, (void *)(long)WSTOPSIG(st));
        usleep(5000);
    }
    return -1;
}

static void let_go(long phone)
{
    (void)phone;
    while (held.n > 0) ptrace(PTRACE_DETACH, held.t[--held.n], NULL, NULL);
}

static int hold(long phone)
{
    char p[64];
    snprintf(p, sizeof p, "/proc/%ld/task", phone);
    for (int found = 1, round = 0; found && round < 20; round++) {      /* until no thread is new */
        DIR *d = opendir(p);
        found = 0;
        if (!d) return -1;
        for (struct dirent *e; (e = readdir(d));) {
            pid_t t = (pid_t)atoi(e->d_name);
            int k = 0;
            while (k < held.n && held.t[k] != t) k++;
            if (t <= 0 || k < held.n) continue;
            if (held.n == MAXTHREAD) { closedir(d); return -1; }
            if (ptrace(PTRACE_ATTACH, t, NULL, NULL) != 0) {
                if (errno == ESRCH) continue;       /* it has just ended */
                closedir(d);
                return -1;
            }
            found = 1;
            if (stopped(t, 1000) == 0) held.t[held.n++] = t;
            else if (kill(t, 0) == 0 && t == phone) { closedir(d); return -1; }
        }
        closedir(d);
    }
    return held.n ? 0 : -1;
}
#else
static void let_go(long phone) { kill((pid_t)phone, SIGCONT); }
static int hold(long phone) { return kill((pid_t)phone, SIGSTOP); }
#endif

/* The guardian: a process that does nothing but hold the phone app, and lets it go when the engine says so, ends for any reason, or is
 * silent for 20 s. Returns 0 when the phone app is held. */
static int guardian(dg_bt *b, long phone)
{
    int in[2], back[2];
    if (pipe(in) != 0) return -1;
    if (pipe(back) != 0) { close(in[0]); close(in[1]); return -1; }
    pid_t engine = getpid(), k = fork();
    if (k == 0) {
        pid_t g = fork();       /* a grandchild: nobody has to wait for it */
        if (g != 0) _exit(g < 0 ? 1 : 0);
        setsid();
        for (int i = 0; i < 256; i++) if (i != in[0] && i != back[1]) close(i);
        signal(SIGTERM, SIG_IGN);
        signal(SIGHUP, SIG_IGN);
        signal(SIGPIPE, SIG_IGN);
        int ok = hold(phone) == 0;
        if (write(back[1], ok ? "+" : "-", 1) != 1) ok = 0;
        while (ok) {
            struct pollfd p = { in[0], POLLIN, 0 };
            char t[64];
            int r = poll(&p, 1, 20000);
            if (r < 0 && errno == EINTR) continue;
            if (r > 0) {
                ssize_t n = read(in[0], t, sizeof t);
                if (n > 0 || (n < 0 && errno == EINTR)) continue;
            } else kill(engine, SIGKILL);       /* hung */
            break;
        }
        let_go(phone);
        _exit(0);
    }
    close(in[0]);
    close(back[1]);
    int st = 1;
    if (k > 0) while (waitpid(k, &st, 0) < 0 && errno == EINTR) { }
    struct pollfd p = { back[0], POLLIN, 0 };
    char c = '-';
    if (k < 0 || !WIFEXITED(st) || WEXITSTATUS(st) || poll(&p, 1, 8000) != 1 || read(back[0], &c, 1) != 1 || c != '+') {
        close(in[1]);
        close(back[0]);
        usleep(100000);
        if (proc_state(phone) == 'T') kill((pid_t)phone, SIGCONT);
        return -1;
    }
    fcntl(in[1], F_SETFD, FD_CLOEXEC);
    fcntl(back[0], F_SETFD, FD_CLOEXEC);
    fcntl(in[1], F_SETFL, O_NONBLOCK);
    b->guard = in[1];
    b->guard_back = back[0];
    return 0;
}

static void guardian_end(dg_bt *b)      /* returns when the phone app runs again */
{
    struct pollfd p = { b->guard_back, POLLIN, 0 };
    char c;
    if (b->guard < 0) return;
    close(b->guard);
    while (poll(&p, 1, 2000) == 1 && read(b->guard_back, &c, 1) > 0) { }
    close(b->guard_back);
    b->guard = b->guard_back = -1;
    usleep(20000);
    if (proc_state(b->phone) == 'T') kill((pid_t)b->phone, SIGCONT);    /* somebody killed the guardian: better a restart than a dead phone */
}

void dg_bt_beat(dg_bt *b)
{
    if (b->guard >= 0 && b->state != DG_BT_NONE && write(b->guard, ".", 1) < 0 && errno == EPIPE) b->lost = 1;
}

/* ---------------------------------------------------------------- reading the module */
int dg_bt_likely(const char *n)
{
    static const char *const W[] = { "OBD", "ELM", "VLINK", "V-LINK", "VGATE", "ICAR", "VEEPEAK", "KONNWEI", "CARISTA", "VIECAR", "SCAN", "BIMMER", "TORQUE", "CANBUS", "STN" };
    for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) if (strcasestr(n, W[i])) return 1;
    return 0;
}

/* The trace never holds names or numbers of phones or other people's things: only lines about the link, and names of dongles. */
static void trace_line(const char *l)
{
    static const char *const SHOW[] = { "OK", "&BSCR", "&SDP", "&BDIN", "&PAIRR", "&PAIRP", "&SSPP", "&LPBD" };
    char t[200];
    const char *q = strchr(l, '"');
    int show = strstr(l, "ERROR") != NULL;
    for (size_t i = 0; i < sizeof SHOW / sizeof SHOW[0]; i++) if (!strncmp(l, SHOW[i], strlen(SHOW[i]))) show = 1;
    if (!show || (q && !dg_bt_likely(q))) snprintf(t, sizeof t, "%.*s ...", (int)strcspn(l, ":=,\""), l);
    else snprintf(t, sizeof t, "%s", l);
    dg_trace("bt<", t, strlen(t));
}

static void on_line(dg_bt *b, const char *l)
{
    int p, a, c, s = 0, e = 0;
    trace_line(l);
    if (!strcmp(l, "OK")) { b->resp_ok = 1; return; }
    if (strstr(l, "ERROR")) { b->resp_err = 1; snprintf(b->resp, sizeof b->resp, "%s", l); return; }
    if (!strncmp(l, "RING", 4) || !strncmp(l, "+RING", 5) || !strncmp(l, "&RING", 5) || !strncmp(l, "+CLIP", 5) || !strncmp(l, "+CCWA", 5)) { b->call = 1; return; }
    if (sscanf(l, "&BSCR:P%d,%d,%d,%d,%d", &p, &a, &c, &s, &e) >= 4 && p == b->p && s == SPP && a == 1 && c == 0) {
        if (b->state == DG_BT_LINKED) b->lost = 1;
        b->state = DG_BT_OPEN;
    }
    if (!strncmp(l, "&SSPP:", 6) || !strncmp(l, "&PAIRP:", 7)) { b->prompt = l[1] == 'S' ? 2 : 1; snprintf(b->prompt_line, sizeof b->prompt_line, "%s", l); }
    size_t k = strlen(l);
    if (b->nlines + k + 2 < sizeof b->lines) {
        memcpy(b->lines + b->nlines, l, k);
        b->lines[b->nlines + k] = '\n';
        b->nlines += k + 1;
        b->lines[b->nlines] = 0;
    }
}

static void parse(dg_bt *b)
{
    size_t i = 0;
    for (;;) {
        while (i < b->nin && (b->in[i] == '\r' || b->in[i] == '\n')) i++;
        size_t left = b->nin - i;
        const char *s = (const char *)b->in + i;
        if (!left) break;
        size_t m = left < 6 ? left : 6;
        if (!memcmp(s, "&SPRX:", m)) {      /* &SPRX:<n>,"<n bytes, anything>" */
            size_t k = 6, n = 0;
            while (k < left && isdigit((unsigned char)s[k])) n = n * 10 + (size_t)(s[k++] - '0');
            if (left < 6 || k + 2 > left) break;
            if (n > 2048 || s[k] != ',' || s[k + 1] != '"') { i += 6; continue; }
            if (k + 2 + n + 1 > left) break;
            if (b->nrx + n <= sizeof b->rx) { memcpy(b->rx + b->nrx, s + k + 2, n); b->nrx += n; }
            i += k + 2 + n + 1;
            continue;
        }
        size_t k = 0;
        while (k < left && s[k] != '\r' && s[k] != '\n') k++;
        if (k == left) break;
        char l[512];
        size_t w = 0;
        for (size_t j = 0; j < k && w + 1 < sizeof l; j++) if (s[j]) l[w++] = s[j];
        l[w] = 0;
        i += k;
        if (w) on_line(b, l);
    }
    memmove(b->in, b->in + i, b->nin - i);
    b->nin -= i;
    if (b->nin == sizeof b->in) b->nin = 0;     /* no line can be this long: start again */
}

static int fill(dg_bt *b, int ms)   /* 1 something came, 0 time over, DG_ELOST */
{
    struct pollfd p = { b->fd, POLLIN, 0 };
    dg_bt_beat(b);
    int r = poll(&p, 1, ms);
    if (r <= 0) return r < 0 && errno != EINTR ? DG_ELOST : 0;
    ssize_t n = read(b->fd, b->in + b->nin, sizeof b->in - b->nin);
    if (n < 0) return errno == EAGAIN || errno == EINTR ? 0 : DG_ELOST;
    if (n == 0) return DG_ELOST;
    b->nin += (size_t)n;
    parse(b);
    return 1;
}

static int put(dg_bt *b, const void *d, size_t n)
{
    const uint8_t *p = d;
    uint64_t end = dg_now() + 3000;
    while (n) {
        ssize_t w = write(b->fd, p, n);
        if (w > 0) { p += w; n -= (size_t)w; continue; }
        if (w < 0 && errno != EAGAIN && errno != EINTR) return DG_ELOST;
        if (dg_now() > end) return DG_ETIME;
        struct pollfd q = { b->fd, POLLOUT, 0 };
        poll(&q, 1, 200);
        dg_bt_beat(b);
    }
    return 0;
}

static int at(dg_bt *b, const char *c, int ms)      /* 1 OK, -1 ERROR, DG_ETIME, DG_ELOST */
{
    char t[128];
    b->resp_ok = b->resp_err = 0;
    b->nlines = 0;
    b->lines[0] = b->resp[0] = 0;
    dg_trace("bt>", c, strlen(c));
    int n = snprintf(t, sizeof t, "%s\r", c), r = put(b, t, (size_t)n);
    if (r) return r;
    for (uint64_t end = dg_now() + (uint64_t)ms, now; (now = dg_now()) < end;) {
        if ((r = fill(b, end - now > 500 ? 500 : (int)(end - now))) < 0) return r;
        if (b->resp_ok) return 1;
        if (b->resp_err) return -1;
    }
    return DG_ETIME;
}

/* ---------------------------------------------------------------- open, close */
int dg_bt_open(dg_bt *b, char *err, size_t n)
{
    const char *dev = getenv("G80_DIAG_UART");      /* tests */
    memset(b, 0, sizeof *b);
    b->fd = b->guard = b->guard_back = b->p = -1;
    long phone = find_phone();
    if (phone <= 1) { snprintf(err, n, "The car's Bluetooth is not ready yet. Try again in a minute."); return -1; }
    b->fd = open(dev ? dev : "/dev/ttyPCH0", O_RDWR | O_NOCTTY | O_NONBLOCK | O_CLOEXEC);
    if (b->fd < 0) { snprintf(err, n, "The Bluetooth module cannot be opened (%s).", strerror(errno)); return -1; }
    int quiet = 0;      /* wait for a pause in the traffic, so that no answer is cut in two */
    for (int i = 0; i < 60 && quiet < 4; i++) {
        int k = 0;
        quiet = ioctl(b->fd, FIONREAD, &k) == 0 && k > 0 ? 0 : quiet + 1;
        usleep(50000);
    }
    if (guardian(b, phone) != 0) { close(b->fd); b->fd = -1; snprintf(err, n, "The phone app cannot be paused."); return -1; }
    b->phone = phone;
    b->state = DG_BT_OPEN;
    usleep(50000);
    int r = at(b, "AT&LPBD", 2500);
    if (r != 1) r = at(b, "AT&LPBD", 2500);     /* the first one may have met the end of an old command */
    if (r != 1) {
        snprintf(err, n, "The Bluetooth module does not answer.");
        dg_bt_close(b, 1);
        return -1;
    }
    if (b->call) { snprintf(err, n, "A call is coming in. Try again after it."); dg_bt_close(b, 1); return -1; }
    return 0;
}

void dg_bt_close(dg_bt *b, int quick)
{
    if (b->state == DG_BT_LINKED && b->p >= 0 && b->fd >= 0) {
        char c[40];
        snprintf(c, sizeof c, "AT&BSCQ=P%d,1,%d", b->p, SPP);
        if (at(b, c, quick ? 250 : 1000) == 1)
            for (uint64_t end = dg_now() + (quick ? 250 : 1500); b->state == DG_BT_LINKED && dg_now() < end;) if (fill(b, 100) < 0) break;
    }
    guardian_end(b);
    if (b->fd >= 0) close(b->fd);
    b->fd = b->p = -1;
    b->phone = 0;
    b->state = DG_BT_NONE;
    b->nin = b->nrx = 0;
}

/* ---------------------------------------------------------------- finding and pairing */
static int quoted(const char *l, char *out, size_t max, const char **after)    /* <n>,"<n bytes>": by length, names may hold quotes */
{
    int n = atoi(l);
    const char *q = strchr(l, '"');
    if (!q || n < 0 || (size_t)n > strlen(q + 1)) return -1;
    snprintf(out, max, "%.*s", n, q + 1);
    *after = q + 1 + n;
    return 0;
}

static int addr_after(const char *p, char out[16])   /* ",ADDR": 12 hex digits */
{
    while (*p == '"' || *p == ',') p++;
    for (int i = 0; i < 12; i++) { if (!isxdigit((unsigned char)p[i])) return -1; out[i] = (char)toupper((unsigned char)p[i]); }
    out[12] = 0;
    return 0;
}

int dg_bt_paired(dg_bt *b, dg_btdev *d, int max)
{
    int r = at(b, "AT&LPBD", 3000), n = 0;
    if (r != 1) return r == -1 ? DG_EIO : r;
    for (uint64_t end = dg_now() + 600; !strstr(b->lines, "&LPBD:END") && dg_now() < end;) if (fill(b, 100) < 0) break;
    char *save = NULL;
    for (char *l = strtok_r(b->lines, "\n", &save); l && n < max; l = strtok_r(NULL, "\n", &save)) {
        int p;
        const char *q;
        if (sscanf(l, "&LPBD:P%d,", &p) != 1 || !(q = strchr(l, ','))) continue;
        memset(&d[n], 0, sizeof d[n]);
        d[n].idx = p;
        if (quoted(q + 1, d[n].name, sizeof d[n].name, &q) || addr_after(q, d[n].addr)) continue;
        d[n].likely = dg_bt_likely(d[n].name);
        n++;
    }
    return n;
}

int dg_bt_search(dg_bt *b, int secs, void (*found)(const dg_btdev *))
{
    char c[40];
    snprintf(c, sizeof c, "AT&BDI=1,%d,30", secs);
    int r = at(b, c, 3000), done = 0;
    if (r != 1) return r == -1 ? DG_EIO : r;
    for (uint64_t end = dg_now() + (uint64_t)secs * 1000 + 4000; !done && dg_now() < end;) {
        for (char *l; !done && (l = b->lines, b->nlines);) {
            char *e = strchr(l, '\n'), one[512];
            size_t k = e ? (size_t)(e - l) : b->nlines;
            snprintf(one, sizeof one, "%.*s", (int)k, l);
            memmove(l, l + k + 1, b->nlines - k);
            b->nlines -= k + 1;
            dg_btdev d;
            memset(&d, 0, sizeof d);
            const char *q;
            if (!strncmp(one, "&BDIN:END", 9)) done = 1;
            else if (sscanf(one, "&BDIN:I%d,", &d.idx) == 1 && (q = strchr(one, ',')) && !quoted(q + 1, d.name, sizeof d.name, &q) && !addr_after(q, d.addr)) {
                const char *cod = strchr(q, ',') ? strchr(strchr(q, ',') + 1, ',') : NULL;
                d.cod = cod ? (int)strtol(cod + 1, NULL, 16) : 0;
                d.likely = dg_bt_likely(d.name);
                found(&d);
            }
        }
        if (done) break;
        if (b->call) { done = -2; break; }
        if (dg_wait(-1, 0) == DG_EABORT) { done = -1; break; }
        if ((r = fill(b, 200)) < 0) return r;
    }
    if (done != 1) at(b, "AT&BDI=0", 1500);
    return done == -1 ? DG_EABORT : done == -2 ? DG_ELOST : DG_OK;
}

int dg_bt_pair(dg_bt *b, int inq, const char *addr, const char *pin, void (*code)(const char *))
{
    char c[64], a[16];
    b->prompt = 0;
    snprintf(c, sizeof c, "AT&PAIRQ=I%d,%d,\"%s\"", inq, (int)strlen(pin), pin);
    int r = at(b, c, 4000);
    if (r != 1) return r == -1 ? DG_EIO : r;
    for (uint64_t end = dg_now() + 35000; dg_now() < end;) {
        char *l = strstr(b->lines, "&PAIRR:");
        if (l && strchr(l, '\n')) {
            int res = 1, p = -1;
            sscanf(l, "&PAIRR:%d,R0,P%d", &res, &p);
            return res == 0 && p >= 0 && p < MAXPAIR ? p : -1;
        }
        if (b->prompt) {
            /* only our dongle gets a yes; the module may ask about a phone at the same moment */
            int ssp = b->prompt == 2;
            const char *q = strchr(b->prompt_line, ',');
            if (ssp && q) q = strchr(q + 1, ',');
            int mine = q && !addr_after(q, a) && !strcmp(a, addr);
            b->prompt = 0;
            const char *num = strrchr(b->prompt_line, ',');
            if (mine && ssp && num && strlen(num + 1) == 6 && isdigit((unsigned char)num[1])) code(num + 1);
            if (!mine) c[0] = 0;
            else if (ssp) snprintf(c, sizeof c, "AT&SSPP=R0,1");
            else snprintf(c, sizeof c, "AT&PAIRP=R0,0,%d,\"%s\"", (int)strlen(pin), pin);
            if (c[0]) {
                char keep[sizeof b->lines];
                r = at(b, c, 3000);
                snprintf(keep, sizeof keep, "%s", b->lines);
                if (r == -1 && ssp && !strstr(keep, "&PAIRR:")) r = at(b, "AT&SSPP=P1,1", 3000);   /* the form seen in a car's log */
                if (r < -1) return r;
                continue;
            }
        }
        if (b->call) return DG_ELOST;
        if (dg_wait(-1, 0) == DG_EABORT) return DG_EABORT;
        if ((r = fill(b, 200)) < 0) return r;
    }
    return DG_ETIME;
}

int dg_bt_has_serial(dg_bt *b, int p)
{
    char c[40];
    snprintf(c, sizeof c, "AT&SDP=P%d", p);
    int r = at(b, c, 8000);
    if (r != 1) return r == -1 ? DG_EIO : r;
    for (uint64_t end = dg_now() + 12000; dg_now() < end;) {
        char *l = strstr(b->lines, "&SDP:");
        int q, res, bits;
        if (l && strchr(l, '\n') && sscanf(l, "&SDP:P%d,%d,%d", &q, &res, &bits) == 3 && q == p) return res == 0 && (bits & SPP) ? 1 : 0;
        if (b->call) return DG_ELOST;
        if (dg_wait(-1, 0) == DG_EABORT) return DG_EABORT;
        if ((r = fill(b, 200)) < 0) return r;
    }
    return DG_ETIME;
}

int dg_bt_connect(dg_bt *b, int p, int *why)
{
    char c[40];
    *why = 0;
    b->p = p;
    b->lost = 0;
    b->nrx = 0;
    snprintf(c, sizeof c, "AT&BSCQ=P%d,0,%d", p, SPP);
    int r = at(b, c, 5000);
    if (r == -1) { *why = atoi(b->resp + strcspn(b->resp, "0123456789")); return -1; }
    if (r != 1) return r;
    for (uint64_t end = dg_now() + 20000; dg_now() < end;) {
        for (char *l = strstr(b->lines, "&BSCR:"); l; l = strstr(l + 1, "&BSCR:")) {
            int q, a, res, s = 0, e = 0;
            if (!strchr(l, '\n') || sscanf(l, "&BSCR:P%d,%d,%d,%d,%d", &q, &a, &res, &s, &e) < 4 || q != p || a != 0 || s != SPP) continue;
            if (res == 0) { b->state = DG_BT_LINKED; return 0; }
            *why = e;
            return -1;
        }
        if (b->call) return DG_ELOST;
        if (dg_wait(-1, 0) == DG_EABORT) {      /* leave nothing half open */
            snprintf(c, sizeof c, "AT&BSCQ=P%d,2,%d", p, SPP);
            at(b, c, 1500);
            return DG_EABORT;
        }
        if ((r = fill(b, 200)) < 0) return r;
    }
    return DG_ETIME;
}

int dg_bt_unpair(dg_bt *b, int p)
{
    char c[24];
    snprintf(c, sizeof c, "AT&DPA=P%d", p);
    return at(b, c, 4000) == 1 ? 0 : -1;
}

/* ---------------------------------------------------------------- the serial line to the dongle */
int dg_bt_write(dg_io *io, const void *d, size_t n)
{
    dg_bt *b = io->ctx;
    if (n > 512) return DG_EIO;
    for (int tries = 0; tries < 6; tries++) {
        char t[560];
        if (b->lost || b->call || b->state != DG_BT_LINKED) return DG_ELOST;
        int k = snprintf(t, 32, "AT&SPTX=%d,\"", (int)n);
        memcpy(t + k, d, n);
        k += (int)n;
        t[k++] = '"';
        t[k++] = '\r';
        b->resp_ok = b->resp_err = 0;
        b->resp[0] = 0;
        int r = put(b, t, (size_t)k);
        if (r) return r;
        for (uint64_t end = dg_now() + 2500; !b->resp_ok && !b->resp_err; ) {
            if (dg_now() > end) return DG_ETIME;
            if ((r = fill(b, 100)) < 0) return r;
        }
        if (b->resp_ok) return 0;
        if (strstr(b->resp, "5001")) { b->lost = 1; return DG_ELOST; }     /* not connected */
        fill(b, 60);                                                       /* 1004: still sending the last one */
    }
    return DG_EIO;
}

int dg_bt_read(dg_io *io, void *d, size_t max, int ms)
{
    dg_bt *b = io->ctx;
    for (uint64_t end = dg_now() + (uint64_t)ms;;) {
        if (b->nrx) {
            size_t n = b->nrx < max ? b->nrx : max;
            memcpy(d, b->rx, n);
            memmove(b->rx, b->rx + n, b->nrx - n);
            b->nrx -= n;
            return (int)n;
        }
        if (b->lost || b->call) return DG_ELOST;
        uint64_t now = dg_now();
        if (now >= end) return DG_ETIME;
        int r = dg_wait(b->fd, end - now > 500 ? 500 : (int)(end - now));
        if (r == DG_EABORT) return r;
        dg_bt_beat(b);
        if (r == 1 && (r = fill(b, 0)) < 0) return r;
    }
}
