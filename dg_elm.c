#include "dg_io.h"

#include <ctype.h>
#include <string.h>

/* Read until the prompt. The text (without the prompt) is in buf. */
static int until_prompt(dg_elm *e, char *buf, size_t max, int timeout)
{
    size_t n = 0;
    uint64_t end = dg_now() + (uint64_t)timeout;
    for (;;) {
        uint64_t now = dg_now();
        if (now >= end) return DG_ETIME;
        char t[256];
        int r = e->io->read(e->io, t, sizeof t, (int)(end - now));
        if (r < 0) return r;
        for (int i = 0; i < r; i++) {
            if (t[i] == '>') { buf[n] = 0; dg_trace("dongle<", buf, n); return DG_OK; }
            if (t[i] && n + 1 < max) buf[n++] = t[i];
        }
        buf[n] = 0;
    }
}

static int cmd(dg_elm *e, const char *c, char *buf, size_t max, int timeout)
{
    char out[40];
    int r;
    if (e->dirty) {     /* an order interrupted the last answer: any character stops the dongle, then it shows the prompt */
        if ((r = e->io->write(e->io, " ", 1)) != 0) return r;
        r = until_prompt(e, buf, max, 600);
        if (r != DG_OK && r != DG_ETIME) return r;
        e->dirty = 0;
    }
    int n = snprintf(out, sizeof out, "%s\r", c);
    e->dirty = 1;
    dg_trace("dongle>", c, strlen(c));
    if ((r = e->io->write(e->io, out, (size_t)n)) != 0) return r;
    r = until_prompt(e, buf, max, timeout);
    if (r == DG_OK) e->dirty = 0;
    return r;
}

int dg_elm_volt(dg_elm *e)
{
    char b[256];
    int r = cmd(e, "ATRV", b, sizeof b, 1500);
    if (r != DG_OK) return r;
    size_t k = 0;
    for (char *p = b; *p && k + 1 < sizeof e->volt; p++) if (isdigit((unsigned char)*p) || *p == '.') e->volt[k++] = *p;
    e->volt[k] = 0;
    return DG_OK;
}

int dg_elm_open(dg_elm *e, dg_io *io)
{
    static const char *const SETUP[] = { "ATE0", "ATL0", "ATS0", "ATH1", "ATCAF1", "ATAT1", "ATST32", "ATSP6" };
    char b[1024];
    int r;
    memset(e, 0, sizeof *e);
    e->io = io;
    e->hdr = -1;
    e->dirty = 1;       /* whatever an earlier user left: a space and the prompt */
    r = cmd(e, "ATZ", b, sizeof b, 4000);
    if (r == DG_ETIME) r = cmd(e, "ATZ", b, sizeof b, 4000);
    if (r != DG_OK) return r == DG_ETIME ? DG_EIO : r;
    for (size_t i = 0; i < sizeof SETUP / sizeof SETUP[0]; i++) {
        if ((r = cmd(e, SETUP[i], b, sizeof b, 2000)) != DG_OK) return r == DG_ETIME ? DG_EIO : r;
        if (!strstr(b, "OK") && strcmp(SETUP[i], "ATAT1") && strcmp(SETUP[i], "ATCAF1")) return DG_EIO;
    }
    if ((r = cmd(e, "ATI", b, sizeof b, 2000)) != DG_OK) return r == DG_ETIME ? DG_EIO : r;
    char *p = b;
    while (*p && !isalnum((unsigned char)*p)) p++;
    size_t k = 0;
    while (p[k] >= ' ' && p[k] < 127 && k + 1 < sizeof e->adapter) { e->adapter[k] = p[k]; k++; }
    e->adapter[k] = 0;
    if (!k) return DG_EIO;
    r = dg_elm_volt(e);
    return r == DG_ETIME ? DG_OK : r;
}

static int set_header(dg_elm *e, int hdr)
{
    char c[32], b[256];
    int r;
    if (e->hdr == hdr) return DG_OK;
    e->hdr = -1;
    snprintf(c, sizeof c, "ATSH%03X", (unsigned)hdr);
    if ((r = cmd(e, c, b, sizeof b, 1500)) != DG_OK) return r;
    if (!strstr(b, "OK")) return DG_EIO;
    snprintf(c, sizeof c, "ATCRA%03X", (unsigned)(hdr + 8));
    if ((r = cmd(e, c, b, sizeof b, 1500)) != DG_OK) return r;
    /* flow control from the same id; old copies of the chip say "?" to these and do it by themselves */
    snprintf(c, sizeof c, "ATFCSH%03X", (unsigned)hdr);
    if ((r = cmd(e, c, b, sizeof b, 1500)) != DG_OK) return r;
    if (strstr(b, "OK")) {
        if ((r = cmd(e, "ATFCSD300000", b, sizeof b, 1500)) != DG_OK) return r;
        if ((r = cmd(e, "ATFCSM1", b, sizeof b, 1500)) != DG_OK) return r;
    }
    e->hdr = hdr;
    return DG_OK;
}

int dg_ask(dg_elm *e, int hdr, const char *req, dg_msg *out, int mode)
{
    uint8_t q[8];
    char b[4096];
    int n = dg_hex(req, q, sizeof q), r;
    memset(out, 0, sizeof *out);
    if (n < 1 || !dg_allowed(q, (size_t)n, mode) || hdr < 0x700 || hdr > 0x7F7 || (hdr & 8)) return DG_EDENY;
    if ((r = set_header(e, hdr)) != DG_OK) return r;
    int slow = 0, got = 0;
    for (int i = 0; i < 3; i++) {
        if ((r = cmd(e, req, b, sizeof b, 6000)) != DG_OK) break;
        got = dg_isotp(b, hdr + 8, out);
        if (got == 1) break;
        if (out->pending) {     /* "still working": ask again with the longest wait (1 s) */
            char t[64];
            if (!slow && (r = cmd(e, "ATSTFF", t, sizeof t, 1500)) != DG_OK) break;
            slow = 1;
            dg_wait(-1, 300);
        } else if (got == 0 || i == 1) break;       /* silence; a broken answer is asked once more */
    }
    if (slow && r == DG_OK) { char t[64]; r = cmd(e, "ATST32", t, sizeof t, 1500); }
    if (r != DG_OK) return r;
    if (got != 1) return 0;
    /* the answer must belong to the request */
    if (out->d[0] == 0x7F) return out->n >= 3 && out->d[1] == q[0] ? 1 : 0;
    return out->d[0] == (q[0] | 0x40) ? 1 : 0;
}
