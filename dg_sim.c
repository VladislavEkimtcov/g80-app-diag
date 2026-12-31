/* dg_sim.c: an ELM327 in a made-up parked G80 with the ignition on. Manufacturer data are answers recorded on a real 2018 car
 * (dg_sim_data.h); fault codes, VIN and the OBD values are invented. */
#include "dg_io.h"
#include "dg_sim_data.h"

#include <ctype.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

void dg_sim_init(dg_sim *s)
{
    memset(s, 0, sizeof *s);
    s->echo = 1;
    s->hdr = 0x7DF;
    s->ign = 1;
    s->t0 = dg_now();
}

static size_t put(char *o, size_t max, size_t n, const char *t)
{
    while (*t && n + 1 < max) o[n++] = *t++;
    o[n] = 0;
    return n;
}

static size_t line(dg_sim *s, char *o, size_t max, size_t n, const char *frame)     /* "7E8064100..." */
{
    char t[64];
    size_t k = 0;
    const char *f = frame;
    if (!s->headers) f += 3;
    for (size_t i = 0; f[i] && k + 3 < sizeof t; i++) {
        t[k++] = f[i];
        if (s->spaces && ((s->headers && (i == 2 || (i > 2 && !(i & 1)))) || (!s->headers && (i & 1)))) t[k++] = ' ';
    }
    t[k] = 0;
    n = put(o, max, n, t);
    return put(o, max, n, "\r");
}

static size_t reply(dg_sim *s, char *o, size_t max, size_t n, const uint8_t *d, size_t len)
{
    char f[32];
    size_t p = 0;
    int sn = 1;
    uint8_t b[8];
    for (int first = 1; first || p < len; first = 0) {
        memset(b, 0xAA, 8);
        size_t h;
        if (len <= 7) { b[0] = (uint8_t)len; h = 1; }
        else if (first) { b[0] = (uint8_t)(0x10 | len >> 8); b[1] = (uint8_t)len; h = 2; }
        else { b[0] = (uint8_t)(0x20 | (sn++ & 15)); h = 1; }
        for (; h < 8 && p < len; h++) b[h] = d[p++];
        snprintf(f, sizeof f, "%03X%02X%02X%02X%02X%02X%02X%02X%02X", (unsigned)s->hdr + 8, b[0], b[1], b[2], b[3], b[4], b[5], b[6], b[7]);
        n = line(s, o, max, n, f);
    }
    return n;
}

static size_t hexreply(dg_sim *s, char *o, size_t max, size_t n, const char *h)
{
    uint8_t d[128];
    int k = dg_hex(h, d, sizeof d);
    return reply(s, o, max, n, d, (size_t)k);
}

static size_t text(dg_sim *s, char *o, size_t max, size_t n, const char *head, const char *t)
{
    uint8_t d[96];
    int k = dg_hex(head, d, sizeof d);
    size_t l = strlen(t);
    memcpy(d + k, t, l);
    return reply(s, o, max, n, d, (size_t)k + l);
}

static size_t pid01(dg_sim *s, char *o, size_t max, size_t n, int pid)
{
    double t = (double)(dg_now() - s->t0) / 1000.0, w = s->engine ? 1 : 0;
    uint8_t d[6] = { 0x41, (uint8_t)pid, 0, 0, 0, 0 };
    size_t len = 3;
    int v;
    switch (pid) {
    case 0x00: return hexreply(s, o, max, n, "4100BFFEB993");
    case 0x20: return hexreply(s, o, max, n, "4120A007F011");
    case 0x40: return hexreply(s, o, max, n, "4140FED08500");
    case 0x01: return hexreply(s, o, max, n, s->cleared ? "41010007E5E5" : "41018207E500");
    case 0x41: return hexreply(s, o, max, n, "4141000FE500");
    case 0x0C: v = (int)(w * (660 + 40 * sin(t)) * 4); d[2] = (uint8_t)(v >> 8); d[3] = (uint8_t)v; len = 4; break;
    case 0x0D: d[2] = 0; break;
    case 0x05: d[2] = (uint8_t)(40 + 88 + 2 * sin(t / 9)); break;
    case 0x04: d[2] = (uint8_t)(w * (55 + 9 * sin(t / 2))); break;
    case 0x11: d[2] = (uint8_t)(36 + w * 3 * sin(t)); break;
    case 0x0E: d[2] = (uint8_t)(128 + w * (12 + 5 * sin(t * 1.3))); break;
    case 0x06: case 0x08: d[2] = (uint8_t)(128 + w * 5 * sin(t * (pid == 6 ? 1.1 : 0.8))); break;
    case 0x07: d[2] = 132; break;
    case 0x09: d[2] = 130; break;
    case 0x10: v = (int)(w * (420 + 30 * sin(t))); d[2] = (uint8_t)(v >> 8); d[3] = (uint8_t)v; len = 4; break;
    case 0x0B: d[2] = (uint8_t)(s->engine ? 34 + 2 * sin(t) : 99); break;
    case 0x23: v = 420 + (int)(20 * sin(t)); d[2] = (uint8_t)(v >> 8); d[3] = (uint8_t)v; len = 4; break;
    case 0x44: d[2] = 0x80; d[3] = 0; len = 4; break;
    case 0x2F: d[2] = 158; break;
    case 0x33: d[2] = 99; break;
    case 0x42: v = (int)(s->engine ? 14100 + 60 * sin(t) : 12420 + 20 * sin(t)); d[2] = (uint8_t)(v >> 8); d[3] = (uint8_t)v; len = 4; break;
    case 0x21: case 0x31: d[2] = 0; d[3] = (uint8_t)(pid == 0x21 ? 12 : 210); len = 4; break;
    case 0x30: d[2] = 9; break;
    default: return put(o, max, n, "NO DATA\r");
    }
    return reply(s, o, max, n, d, len);
}

static size_t car(dg_sim *s, const char *q, char *o, size_t max, size_t n)
{
    if (s->dies && !s->offat && !strcmp(q, "010C")) s->offat = dg_now() + (uint64_t)s->dies;      /* for the tests: the ignition goes off a while after this */
    if (!s->ign || (s->offat && dg_now() >= s->offat)) return put(o, max, n, "NO DATA\r");
    if (s->hdr == 0x7E0 && !strncmp(q, "01", 2) && strlen(q) == 4) return pid01(s, o, max, n, (int)strtol(q + 2, NULL, 16));
    static const struct { int hdr; const char *q, *a, *cleared; } A[] = {
        { 0x7E0, "19020D", "59020D0128000804560004", "59020D" },
        { 0x7E0, "03", "43010128", "4300" }, { 0x7E0, "07", "47010456", "4700" }, { 0x7E0, "0A", "4A010128", "4A010128" },
        { 0x7E0, "020200", "4202000128", "4202000000" }, { 0x7E0, "020500", "4205005C", NULL }, { 0x7E0, "020C00", "420C001B58", NULL },
        { 0x7E0, "020D00", "420D0048", NULL }, { 0x7E0, "020400", "4204005A", NULL },
        { 0x7E1, "19020D", "59020D", NULL }, { 0x7E1, "03", "4300", NULL }, { 0x7E1, "07", "4700", NULL }, { 0x7E1, "0A", "4A00", NULL },
        { 0x7D1, "19020C", "7F1911", NULL }, { 0x7D1, "1800FF00", "5801403460", NULL },
        { 0x7D4, "19020C", "7F1911", NULL }, { 0x7D4, "1800FF00", "5800", NULL },
        { 0x7D6, "19020C", "7F1911", NULL }, { 0x7D6, "1800FF00", "5800", NULL },
        { 0x7D2, "19020C", "59020C", NULL }, { 0x7D5, "19020C", "59020C", NULL }, { 0x7D0, "19020C", "59020C", NULL },
        { 0x7C4, "19020C", "59020CC1218708", "59020C" }, { 0x770, "19020C", "7F1931", NULL }, { 0x770, "190209", "7F1931", NULL }, { 0x770, "190208", "590208", NULL }, { 0x740, "19020C", "59020C", NULL },
        { 0x7C6, "19020C", "59020C", NULL }, { 0x7B3, "19020C", "59020C", NULL }, { 0x7A0, "19020C", "7F1931", NULL }, { 0x7A0, "190209", "590209", NULL },
        { 0x7E0, "04", "44", NULL }, { 0x7E1, "04", "44", NULL },
    };
    if (s->hdr == 0x7C4 && !strcmp(q, "19020C") && !(s->hiccup++ & 1)) return line(s, o, max, n, "7CC037F1978AAAAAAAA");    /* "still working" once */
    if (!strcmp(q, "04")) s->cleared = s->hdr == 0x7E0 ? 1 : s->cleared;
    if (!strcmp(q, "14FFFFFF")) { s->cleared = 1; return hexreply(s, o, max, n, "54"); }
    if (!strcmp(q, "14FF00")) return hexreply(s, o, max, n, "54FF00");
    for (size_t i = 0; i < sizeof A / sizeof A[0]; i++)
        if (A[i].hdr == s->hdr && !strcmp(A[i].q, q)) return hexreply(s, o, max, n, s->cleared && A[i].cleared ? A[i].cleared : A[i].a);
    if (s->hdr == 0x7E0 && !strcmp(q, "0902")) return text(s, o, max, n, "490201", "DEMO0G80000000000");
    if (s->hdr == 0x7E0 && !strcmp(q, "0904")) return text(s, o, max, n, "490401", "DEMO-ENGINE-CAL1");
    if (s->hdr == 0x7E0 && !strcmp(q, "0906")) return hexreply(s, o, max, n, "4906011234ABCD");
    if (s->hdr == 0x7D0 && !strcmp(q, "22F100")) return text(s, o, max, n, "62F100", "DH__ SCC DEMO     1.00 1.01 96400-B1120");
    if (s->hdr == 0x7C4 && !strcmp(q, "22F100")) return text(s, o, max, n, "62F100", "DH LKAS DEMO 1.01 95895-B1500 160104");
    for (size_t i = 0; i < sizeof DG_SIM / sizeof DG_SIM[0]; i++)
        if (DG_SIM[i].hdr == s->hdr && !strcmp(DG_SIM[i].req, q)) {
            const char *p = DG_SIM[i].frames;
            while (*p) {
                char f[32];
                size_t k = strcspn(p, " ");
                memcpy(f, p, k);
                f[k] = 0;
                n = line(s, o, max, n, f);
                p += k + (p[k] == ' ');
            }
            return n;
        }
    for (size_t i = 0; i < sizeof A / sizeof A[0]; i++)
        if (A[i].hdr == s->hdr) {
            char t[8];
            snprintf(t, sizeof t, "7F%c%c%s", q[0], q[1], !strncmp(q, "22", 2) || !strncmp(q, "21", 2) ? "31" : "11");
            return hexreply(s, o, max, n, t);
        }
    return put(o, max, n, "NO DATA\r");
}

static size_t command(dg_sim *s, const char *c, char *o, size_t max, size_t n)
{
    if (strncmp(c, "AT", 2)) {
        n = car(s, c, o, max, n);
        return put(o, max, n, "\r>");
    }
    const char *a = c + 2, *r = "OK";
    char t[32];
    if (!strcmp(a, "Z")) { uint64_t t0 = s->t0; int cl = s->cleared, en = s->engine, ig = s->ign, di = s->dies; dg_sim_init(s); s->dies = di; s->t0 = t0; s->cleared = cl; s->engine = en; s->ign = ig; s->spaces = 1; r = "\r\rELM327 v1.5"; }
    else if (!strcmp(a, "I")) r = "ELM327 v1.5 (demo)";
    else if (!strcmp(a, "RV")) { snprintf(t, sizeof t, "%.1fV", s->engine ? 14.1 : 12.4); r = t; }
    else if (!strcmp(a, "E0") || !strcmp(a, "E1")) s->echo = a[1] == '1';
    else if (!strcmp(a, "S0") || !strcmp(a, "S1")) s->spaces = a[1] == '1';
    else if (!strcmp(a, "H0") || !strcmp(a, "H1")) s->headers = a[1] == '1';
    else if (!strncmp(a, "SH", 2)) s->hdr = (int)strtol(a + 2, NULL, 16);
    else if (!strcmp(a, "L0") || !strcmp(a, "CAF1") || !strcmp(a, "AT1") || !strncmp(a, "ST", 2) || !strncmp(a, "SP", 2) || !strncmp(a, "CRA", 3) || !strncmp(a, "FC", 2)) { }
    else r = "?";
    n = put(o, max, n, r);
    return put(o, max, n, "\r\r>");
}

size_t dg_sim_feed(dg_sim *s, const void *in, size_t len, char *out, size_t max)
{
    size_t n = 0;
    const char *p = in;
    for (size_t i = 0; i < len; i++) {
        if (p[i] != '\r') {
            if (p[i] > ' ' && s->n + 1 < sizeof s->line) s->line[s->n++] = (char)toupper((unsigned char)p[i]);
            continue;
        }
        s->line[s->n] = 0;
        s->n = 0;
        if (!s->line[0]) strcpy(s->line, s->last);      /* an empty line repeats the last command */
        else strcpy(s->last, s->line);
        if (s->echo) { n = put(out, max, n, s->line); n = put(out, max, n, "\r"); }
        char c[80];
        strcpy(c, s->line);
        n = command(s, c, out, max, n);
    }
    return n;
}
