#include "dg_proto.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

static int nib(int c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

int dg_hex(const char *s, uint8_t *out, size_t max)
{
    size_t n = 0;
    while (*s) {
        int a = nib(s[0]), b = a < 0 ? -1 : nib(s[1]);
        if (b < 0 || n >= max) return -1;
        out[n++] = (uint8_t)(a << 4 | b);
        s += 2;
    }
    return (int)n;
}

/* Reading only, plus clearing codes when armed. Never here: sessions (10), reset (11), security (27), writing (2E, 3B), outputs
 * (2F, 30), routines (31), programming (34-37), communication control (28, 85), OBD mode 08. A request with a service that is
 * not in this list is not sent, whoever asks. */
int dg_allowed(const uint8_t *q, size_t n, int mode)
{
    if (n < 1 || n > 7) return 0;
    switch (q[0]) {
    case 0x01: case 0x02: case 0x09: return n >= 2;
    case 0x03: case 0x07: case 0x0A: return n == 1;
    case 0x18: return n == 4;                                       /* read codes, KWP2000 */
    case 0x19: return n >= 2 && (q[1] <= 0x0F && q[1] != 0);        /* read codes, UDS: all sub-functions read */
    case 0x1A: case 0x21: return n == 2;                            /* read by local identifier */
    case 0x22: return n == 3;                                       /* read by identifier */
    case 0x3E: return n <= 2;                                       /* "are you there" */
    case 0x04: return mode == DG_CLEAR && n == 1;
    case 0x14: return mode == DG_CLEAR && ((n == 4 && q[1] == 0xFF && q[2] == 0xFF && q[3] == 0xFF) || (n == 3 && q[1] == 0xFF && q[2] == 0));
    default: return 0;
    }
}

int dg_isotp(const char *text, int rx, dg_msg *out)
{
    size_t need = 0;
    int next = -1, broken = 0, have = 0;
    memset(out, 0, sizeof *out);
    for (const char *p = text; *p;) {
        char l[64];
        size_t k = 0;
        while (*p && *p != '\r' && *p != '\n' && *p != '>') {
            if (*p != ' ' && k + 1 < sizeof l) l[k++] = *p;
            p++;
        }
        while (*p == '\r' || *p == '\n' || *p == '>') p++;
        l[k] = 0;
        if (!k) continue;
        if (strstr(l, "NODATA")) { out->nodata = 1; continue; }
        if (strstr(l, "ERROR") || strstr(l, "UNABLE") || strstr(l, "STOPPED") || strstr(l, "FULL") || strstr(l, "BUSBUSY") || strstr(l, "RESET") || !strcmp(l, "?")) { out->error = 1; continue; }
        uint8_t b[16];
        if (k < 5 || !(k & 1) || nib(l[0]) < 0 || nib(l[1]) < 0 || nib(l[2]) < 0) continue;
        if ((nib(l[0]) << 8 | nib(l[1]) << 4 | nib(l[2])) != rx) continue;
        int n = dg_hex(l + 3, b, sizeof b);
        if (n < 2 || n > 8) continue;
        if (b[0] >> 4 == 0) {
            int len = b[0] & 15;
            if (!len || len > n - 1) { broken = 1; continue; }
            if (len >= 3 && b[1] == 0x7F && b[3] == 0x78) { out->pending = 1; continue; }
            if (have) continue;     /* the first complete answer counts */
            memcpy(out->d, b + 1, (size_t)len);
            out->n = (size_t)len;
            have = 1;
            next = -1;
        } else if (b[0] >> 4 == 1 && !have) {
            need = (size_t)((b[0] & 15) << 8 | b[1]);
            if (need > DG_MAXMSG || need < 8 || n < 8) { broken = 1; next = -1; continue; }
            memcpy(out->d, b + 2, 6);
            out->n = 6;
            next = 1;
        } else if (b[0] >> 4 == 2 && next >= 0) {
            if ((b[0] & 15) != next) { broken = 1; next = -1; continue; }
            size_t c = need - out->n;
            if (c > (size_t)n - 1) c = (size_t)n - 1;
            memcpy(out->d + out->n, b + 1, c);
            out->n += c;
            next = (next + 1) & 15;
            if (out->n >= need) { have = 1; next = -1; }
        }
    }
    if (have) return 1;
    out->n = 0;
    return broken || next >= 0 ? -1 : 0;
}

void dg_dtc_name(int hi, int lo, char out[6])
{
    snprintf(out, 6, "%c%X%X%02X", "PCBU"[hi >> 6 & 3], (unsigned)(hi >> 4 & 3), (unsigned)(hi & 15), (unsigned)(lo & 255));
}

int dg_dtcs(const uint8_t *d, size_t n, int hdr, dg_dtc *out, int max)
{
    int c = 0;
    if (n >= 3 && d[0] == 0x59 && d[1] == 0x02) {
        for (size_t i = 3; i + 4 <= n && c < max; i += 4) {
            if (!d[i] && !d[i + 1] && !d[i + 2]) continue;
            dg_dtc *t = &out[c++];
            char nm[6];
            dg_dtc_name(d[i], d[i + 1], nm);
            snprintf(t->code, sizeof t->code, d[i + 2] ? "%s-%02X" : "%s", nm, d[i + 2]);
            int s = t->status = d[i + 3];
            t->proto = DG_DTC_UDS;
            t->flags = (s & 0x01 ? DG_F_NOW : 0) | (s & 0x04 ? DG_F_PENDING : 0) | (s & 0x08 ? DG_F_STORED : 0) | (s & 0x80 ? DG_F_LAMP : 0);
        }
        return c;
    }
    if (n >= 2 && d[0] == 0x58) {
        for (size_t i = 2; i + 3 <= n && c < max && c < d[1]; i += 3) {
            if (!d[i] && !d[i + 1]) continue;
            dg_dtc *t = &out[c++];
            char nm[6];
            dg_dtc_name(d[i], d[i + 1], nm);
            snprintf(t->code, sizeof t->code, "%s", nm);
            int s = t->status = d[i + 2];
            t->proto = DG_DTC_KWP;
            /* the limits of the car's own scanner */
            t->flags = DG_F_STORED | (s >= (hdr == 0x7E0 || hdr == 0x7E1 ? 0x80 : 0xE0) ? DG_F_NOW : 0);
        }
        return c;
    }
    if (n >= 1 && (d[0] == 0x43 || d[0] == 0x47 || d[0] == 0x4A)) {
        for (size_t i = 2; i + 2 <= n && c < max; i += 2) {     /* CAN: a count byte, then the codes */
            if (!d[i] && !d[i + 1]) continue;
            dg_dtc *t = &out[c++];
            dg_dtc_name(d[i], d[i + 1], t->code);
            t->proto = DG_DTC_OBD;
            t->status = 0;
            t->flags = d[0] == 0x43 ? DG_F_STORED | DG_F_LAMP : d[0] == 0x47 ? DG_F_PENDING : DG_F_PERMANENT;
        }
        return c;
    }
    return -1;
}

const char *dg_failure_type(int b)     /* ISO 15031-6 / SAE J2012-DA, the common ones */
{
    static const struct { int b; const char *t; } T[] = {
        { 0x01, "General electrical failure" }, { 0x02, "General signal failure" }, { 0x04, "System internal failure" },
        { 0x07, "Mechanical failure" }, { 0x09, "Component failure" }, { 0x11, "Circuit short to ground" },
        { 0x12, "Circuit short to battery" }, { 0x13, "Circuit open" }, { 0x14, "Circuit short to ground or open" },
        { 0x15, "Circuit short to battery or open" }, { 0x16, "Voltage below threshold" }, { 0x17, "Voltage above threshold" },
        { 0x18, "Current below threshold" }, { 0x19, "Current above threshold" }, { 0x1A, "Resistance below threshold" },
        { 0x1B, "Resistance above threshold" }, { 0x1C, "Voltage out of range" }, { 0x1D, "Current out of range" },
        { 0x1E, "Resistance out of range" }, { 0x1F, "Circuit intermittent" }, { 0x21, "Signal amplitude too low" },
        { 0x22, "Signal amplitude too high" }, { 0x23, "Signal stuck low" }, { 0x24, "Signal stuck high" },
        { 0x29, "Signal invalid" }, { 0x31, "No signal" }, { 0x41, "Checksum failure" }, { 0x42, "Memory failure" },
        { 0x44, "Data memory failure" }, { 0x45, "Program memory failure" }, { 0x46, "Calibration memory failure" },
        { 0x47, "Watchdog failure" }, { 0x49, "Internal electronic failure" }, { 0x4B, "Over temperature" },
        { 0x51, "Not programmed" }, { 0x52, "Not activated" }, { 0x54, "Missing calibration" }, { 0x55, "Not configured" },
        { 0x62, "Signals do not match" }, { 0x64, "Signal plausibility failure" }, { 0x68, "Event information" },
        { 0x71, "Actuator stuck" }, { 0x72, "Actuator stuck open" }, { 0x73, "Actuator stuck closed" }, { 0x76, "Wrong mounting position" },
        { 0x78, "Alignment or adjustment incorrect" }, { 0x81, "Invalid data received" }, { 0x82, "Alive counter incorrect" },
        { 0x83, "Protection value incorrect" }, { 0x86, "Signal invalid (bus)" }, { 0x87, "Missing message" }, { 0x88, "Bus off" },
        { 0x92, "Performance or incorrect operation" }, { 0x96, "Component internal failure" }, { 0x98, "Component over temperature" },
    };
    for (size_t i = 0; i < sizeof T / sizeof T[0]; i++) if (T[i].b == b) return T[i].t;
    return NULL;
}

const char *dg_nrc(int c)
{
    switch (c) {
    case 0x10: return "refused";
    case 0x11: case 0x12: case 0x7E: case 0x7F: return "not supported";
    case 0x13: return "wrong length";
    case 0x21: return "busy";
    case 0x22: return "conditions not right (ignition on, engine off?)";
    case 0x31: return "no such data";
    case 0x33: return "locked";
    case 0x78: return "still working";
    default: return "refused";
    }
}

int dg_value(const dg_signal *s, const uint8_t *d, size_t n, double *v)
{
    uint8_t q[4];
    int k = dg_hex(s->req, q, sizeof q);
    if (k < 2 || n < (size_t)k || d[0] != (q[0] | 0x40) || memcmp(d + 1, q + 1, (size_t)k - 1)) return 0;
    d += k;
    n -= (size_t)k;
    if ((size_t)(s->bix + s->len) > n * 8 || s->len > 24) return 0;
    uint32_t r = 0;
    for (int i = 0; i < s->len; i++) r = r << 1 | (d[(s->bix + i) / 8] >> (7 - (s->bix + i) % 8) & 1u);
    if (s->lsb && s->len == 16) r = (r & 255) << 8 | r >> 8;
    double x = s->sign && s->len > 1 && (r >> (s->len - 1) & 1) ? (double)r - (double)(1u << s->len) : (double)r;
    x = x * s->mul / s->div + s->add;
    if ((s->min != 0 || s->max != 0) && (x < s->min - 1e-9 || x > s->max + 1e-9)) return 0;
    *v = x;
    return 1;
}

double dg_convert(dg_unit u, double v, int us, const char **suf, int *dec)
{
    const char *s = "";
    int d = 0;
    switch (u) {
    case DG_U_NUM: break;
    case DG_U_NUM2: d = 2; break;
    case DG_U_C: if (us) { v = v * 1.8 + 32; s = "\xc2\xb0" "F"; } else s = "\xc2\xb0" "C"; break;
    case DG_U_KMH: if (us) { v /= 1.609344; s = " mph"; } else s = " km/h"; break;
    case DG_U_BAR: if (us) { v *= 14.503774; s = " psi"; } else { s = " bar"; d = 2; } break;
    case DG_U_PSI: if (us) { s = " psi"; d = 1; } else { v /= 14.503774; s = " bar"; d = 2; } break;
    case DG_U_KPA: if (us) { v /= 6.894757; s = " psi"; if (fabs(v) < 100) d = 1; } else s = " kPa"; break;
    case DG_U_PCT: s = "%"; if (fabs(v) < 10) d = 1; break;
    case DG_U_V: s = " V"; d = 1; break;
    case DG_U_RPM: s = " rpm"; break;
    case DG_U_DEG: s = "\xc2\xb0"; d = 1; break;
    case DG_U_MS: s = " ms"; d = 2; break;
    case DG_U_NM: if (us) { v *= 0.7375621; s = " lb-ft"; } else s = " Nm"; break;
    case DG_U_GS: s = " g/s"; d = 1; break;
    case DG_U_KM: s = " km"; break;
    case DG_U_MI: s = " mi"; break;
    case DG_U_L: if (us) { v *= 0.264172; s = " gal"; } else s = " L"; d = 1; break;
    default: break;
    }
    if (suf) *suf = s;
    if (dec) *dec = d;
    return v;
}

void dg_format(dg_unit u, double v, int us, char *out, size_t len)
{
    if (u == DG_U_YESNO) { snprintf(out, len, "%s", v != 0 ? "Yes" : "No"); return; }
    if (u == DG_U_ONOFF) { snprintf(out, len, "%s", v != 0 ? "On" : "Off"); return; }
    if (u == DG_U_GEARSEL) {
        static const char *const G[] = { "P", "?", "?", "?", "?", "D", "N", "R", "D", "N", "R", "P", "Manual" };
        int i = (int)v;
        snprintf(out, len, "%s", i >= 0 && i < 13 ? G[i] : "?");
        return;
    }
    const char *s;
    int d;
    v = dg_convert(u, v, us, &s, &d);
    if (fabs(v) < 0.5 * pow(10, -d)) v = 0;     /* no "-0" */
    snprintf(out, len, "%.*f%s", d, v, s);
}
