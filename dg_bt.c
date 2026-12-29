/* dg_bt.c: the dongle by Bluetooth, through the launcher (g80-platform spec 30 section 13, launcher 1.19.1).
 *
 * The launcher pauses the phone, talks to the car's Bluetooth module and gives the phone back when this app leaves the screen, a call comes
 * in or anything dies. Here is only the asking: "bt" lines go out and come in through the app process (diag.c), and the
 * connected dongle is a socket. */
#include "dg_io.h"

#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <unistd.h>

#include "g80app.h"

/* 2: its name says so. 1: it may be one: many clones have the class "uncategorized" (1F00), and one that has not told its name (the module calls it
 * Unknown) has said nothing against it. */
int dg_bt_likely(const char *n, int cod)
{
    static const char *const W[] = { "OBD", "ELM", "VLINK", "V-LINK", "VGATE", "ICAR", "VEEPEAK", "KONNWEI", "CARISTA", "VIECAR", "SCAN", "BIMMER", "TORQUE", "CANBUS", "STN" };
    for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) if (strcasestr(n, W[i])) return 2;
    return (cod & 0x1F00) == 0x1F00 || (!(cod & 0x1F00) && (!*n || !strcmp(n, "Unknown")));
}

static void hang_up(dg_bt *b)
{
    if (b->fd >= 0) close(b->fd);
    b->fd = -1;
}

static int device(const char *l, dg_btdev *d)       /* "ADDR CLASS NAME" */
{
    int n = 0;
    memset(d, 0, sizeof *d);
    if (sscanf(l, "%12s %x %n", d->addr, (unsigned *)&d->cod, &n) < 2) return -1;
    snprintf(d->name, sizeof d->name, "%s", n ? l + n : "");
    d->likely = dg_bt_likely(d->name, (int)d->cod);
    return 0;
}

void dg_bt_event(dg_bt *b, const char *l)
{
    dg_btdev d;
    if (!strncmp(l, "log ", 4)) { dg_trace("bt", l + 4, strlen(l + 4)); return; }
    if (strncmp(l, "found ", 6) && strncmp(l, "device ", 7)) dg_trace("bt", l, strlen(l));
    if (!strcmp(l, "ready")) { b->state = DG_BT_OPEN; b->why[0] = 0; }
    else if (!strncmp(l, "no ", 3)) snprintf(b->why, sizeof b->why, "%s", l + 3);
    else if (!strncmp(l, "gone ", 5)) {
        if (b->state != DG_BT_NONE) { b->over = 1; snprintf(b->why, sizeof b->why, "%s", l + 5); }    /* else we had let go ourselves */
        b->state = DG_BT_NONE;
    } else if (!strcmp(l, "lost")) {
        if (b->state == DG_BT_LINKED) { b->state = DG_BT_OPEN; b->over = 1; snprintf(b->why, sizeof b->why, "link"); }
    } else if (!strncmp(l, "found ", 6)) {
        if (b->found && !device(l + 6, &d)) { b->found(&d); if (b->want[0] && !strcmp(b->want, d.addr)) b->seen = 1; }
    } else if (!strncmp(l, "device ", 7)) { if (b->found && !device(l + 7, &d)) b->found(&d); }
    else if (!strncmp(l, "code ", 5)) { if (b->code) b->code(l + 5); }
    else if (!strncmp(l, "done ", 5)) snprintf(b->done, sizeof b->done, "%s", l + 5);
}

/* Asks and waits. r gets what follows "done <command> ". DG_OK, DG_EABORT (the app wants something else), DG_ELOST, DG_ETIME. */
static int ask(dg_bt *b, int ms, char *r, size_t max, const char *cmd, const char *arg)
{
    char t[120];
    size_t k = strlen(cmd);
    if (b->state == DG_BT_NONE) return DG_ELOST;
    snprintf(t, sizeof t, "%s%s%s", cmd, *arg ? " " : "", arg);
    b->done[0] = 0;
    dg_bt_say(t);
    int stop = 0;
    for (uint64_t end = dg_now() + (uint64_t)ms; dg_now() < end;) {
        if (!stop && dg_wait(-1, 200) == DG_EABORT) { stop = 1; dg_bt_say("cancel"); end = dg_now() + 5000; }
        if (!stop && b->seen) { stop = 2; dg_bt_say("cancel"); end = dg_now() + 5000; }
        if (stop) dg_events(100);
        if (b->state == DG_BT_NONE) return DG_ELOST;
        if (!strncmp(b->done, cmd, k) && b->done[k] == ' ') { snprintf(r, max, "%s", b->done + k + 1); return stop == 1 ? DG_EABORT : DG_OK; }
    }
    return stop == 1 ? DG_EABORT : DG_ETIME;
}

int dg_bt_open(dg_bt *b, char *err, size_t n)
{
    static const struct { const char *why, *text; } W[] = {
        { "launcher", "This needs a newer version of Apps on the car (1.19.1)." },
        { "phone", "The car's Bluetooth is not ready yet. Try again in a minute." },
        { "call", "A call is on. Try again after it." },
        { "module", "The Bluetooth module does not answer." },
        { "device", "The phone app cannot be paused." } };
    if (b->state != DG_BT_NONE) return DG_OK;
    b->why[0] = 0;
    b->over = 0;
    dg_bt_say("on");
    for (uint64_t end = dg_now() + 25000; b->state == DG_BT_NONE && !b->why[0] && dg_now() < end;)
        if (dg_wait(-1, 200) == DG_EABORT) { dg_bt_say("off"); return DG_EABORT; }
    if (b->state != DG_BT_NONE) return DG_OK;
    snprintf(err, n, "The car's Bluetooth cannot be used now (%s).", b->why[0] ? b->why : "no answer");
    for (size_t i = 0; i < sizeof W / sizeof W[0]; i++) if (!strcmp(b->why, W[i].why)) snprintf(err, n, "%s", W[i].text);
    return DG_EIO;
}

void dg_bt_close(dg_bt *b)
{
    hang_up(b);
    if (b->state != DG_BT_NONE) dg_bt_say("off");
    b->state = DG_BT_NONE;
}

/* One look around. want: stop as soon as this address is there ("" = none). DG_OK; DG_EIO: the module did not search, *why is its error number. */
int dg_bt_search(dg_bt *b, int secs, const char *want, void (*found)(const dg_btdev *), int *why)
{
    char r[40], a[8];
    snprintf(a, sizeof a, "%d", secs);
    snprintf(b->want, sizeof b->want, "%s", want);
    b->seen = 0;
    b->found = found;
    int k = ask(b, secs * 1000 + 75000, r, sizeof r, "search", a);     /* a busy module first, the names after the time is over */
    int seen = b->seen;
    b->found = NULL;
    b->want[0] = 0;
    b->seen = 0;
    if (why) *why = !k && !strncmp(r, "refused ", 8) ? atoi(r + 8) : 0;
    return k ? k : seen || !strcmp(r, "ok") ? DG_OK : DG_EIO;
}

/* What the car knows already, phones left out: found is called for each. */
int dg_bt_known(dg_bt *b, void (*found)(const dg_btdev *))
{
    char r[40];
    b->found = found;
    int k = ask(b, 12000, r, sizeof r, "paired", "");
    b->found = NULL;
    return k;
}

int dg_bt_pair(dg_bt *b, const char *addr, const char *pin, void (*code)(const char *), char *r, size_t max)
{
    char a[60];
    snprintf(a, sizeof a, "%s %s", addr, pin);
    b->code = code;
    int k = ask(b, 130000, r, max, "pair", a);
    b->code = NULL;
    return k;
}

int dg_bt_has_serial(dg_bt *b, const char *addr)
{
    char r[40];
    int k = ask(b, 45000, r, sizeof r, "serial", addr);
    return k ? k : !strcmp(r, "none") ? 0 : !strcmp(r, "ok") ? 1 : DG_EIO;
}

int dg_bt_connect(dg_bt *b, const char *addr, char *r, size_t max)
{
    int k = ask(b, 100000, r, max, "connect", addr);
    if (k) return k;
    if (strncmp(r, "ok ", 3)) return DG_EIO;
    b->fd = g80_bt_open(r + 3);
    if (b->fd < 0) { dg_bt_say("disconnect"); snprintf(r, max, "socket"); return DG_EIO; }
    b->state = DG_BT_LINKED;
    return DG_OK;
}

void dg_bt_forget(dg_bt *b, const char *addr)
{
    char r[40];
    ask(b, 12000, r, sizeof r, "forget", addr);
}
