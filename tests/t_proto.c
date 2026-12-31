/* t_proto.c: what may be sent, ISO-TP, codes, and every decoder against answers recorded on a real 2018 G80. */
#include "../dg_signals.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "g80_json.h"

static int bad, checks;
#define OK(c, ...) do { checks++; if (!(c)) { bad++; printf("FAIL line %d: ", __LINE__); printf(__VA_ARGS__); printf("\n"); } } while (0)

static int may(const char *h, int mode) { uint8_t q[16]; int n = dg_hex(h, q, sizeof q); return dg_allowed(q, (size_t)n, mode); }

static void gate(void)
{
    static const char *const YES[] = { "0100", "010C", "020200", "03", "07", "0902", "0A", "1800FF00", "19020D", "19020C", "1A80", "2101", "22F100", "3E00" };
    for (size_t i = 0; i < sizeof YES / sizeof YES[0]; i++) OK(may(YES[i], DG_READ), "%s must be allowed", YES[i]);
    static const char *const CLR[] = { "04", "14FFFFFF", "14FF00" };
    for (size_t i = 0; i < 3; i++) { OK(!may(CLR[i], DG_READ), "%s must need the clear mode", CLR[i]); OK(may(CLR[i], DG_CLEAR), "%s must be allowed when clearing", CLR[i]); }
    OK(!may("140000", DG_CLEAR) && !may("14C12187", DG_CLEAR) && !may("0400", DG_CLEAR), "other forms of clearing");
    /* every other service, in every mode, with 0 to 6 data bytes */
    for (int sid = 0; sid < 256; sid++) {
        if (strchr("\x01\x02\x03\x04\x07\x09\x0A\x14\x18\x19\x1A\x21\x22\x3E", sid) && sid) continue;
        for (size_t n = 1; n <= 7; n++) for (int m = 0; m < 2; m++) { uint8_t q[8] = { (uint8_t)sid, 1, 2, 3, 4, 5, 6 }; OK(!dg_allowed(q, n, m), "service %02X must never be sent", (unsigned)sid); }
    }
    OK(!dg_allowed((const uint8_t *)"\x22\xF1\x00\x00\x00\x00\x00\x00", 8, 0), "longer than one frame");
}

static void tp(void)
{
    dg_msg m;
    OK(dg_isotp("7E8064100BFFEB993AA\r\r", 0x7E8, &m) == 1 && m.n == 6 && m.d[1] == 0, "single frame");
    OK(dg_isotp("7E8 06 41 00 BF FE B9 93\r", 0x7E8, &m) == 1 && m.n == 6, "with spaces");
    OK(dg_isotp("7E9064100BFFEB993AA\r", 0x7E8, &m) == 0, "another module's answer");
    OK(dg_isotp("NO DATA\r", 0x7E8, &m) == 0 && m.nodata, "no data");
    OK(dg_isotp("CAN ERROR\r", 0x7E8, &m) == 0 && m.error, "error");
    OK(dg_isotp("7E8037F1978\r7E80659020D\r", 0x7E8, &m) != 1 && m.pending, "busy, then a short frame");
    OK(dg_isotp("7E8037F1978AAAAAAAA\r7E80359020DAAAAAAAA\r", 0x7E8, &m) == 1 && m.n == 3, "busy, then the answer");
    OK(dg_isotp("7E8100B62BC03ADEE74\r7E821E200622C00AAAA\r", 0x7E8, &m) == 1 && m.n == 11 && m.d[10] == 0, "two frames");
    OK(dg_isotp("7E8101462BC03ADEE74\r7E822E200622C00AAAA\r", 0x7E8, &m) == -1, "a missing frame");
    OK(dg_isotp("7E8101462BC03ADEE74\r7E821E200622C00AAAA\r", 0x7E8, &m) == -1, "a missing end");
    char t[3000] = "7E81FFF000000000000\r";
    OK(dg_isotp(t, 0x7E8, &m) == -1, "longer than the buffer");
    /* noise never breaks it */
    srand(7);
    for (int i = 0; i < 20000; i++) {
        size_t n = (size_t)(rand() % 200);
        for (size_t k = 0; k < n; k++) t[k] = "0123456789ABCDEF7E8 \r\r>Z"[rand() % 24];
        t[n] = 0;
        dg_isotp(t, 0x7E8, &m);
        dg_dtc d[8];
        dg_dtcs(m.d, m.n, 0x7E0, d, 8);
    }
}

static int codes(const char *h, int hdr, dg_dtc *d) { uint8_t b[64]; int n = dg_hex(h, b, sizeof b); return dg_dtcs(b, (size_t)n, hdr, d, 8); }

static void dtcs(void)
{
    dg_dtc d[8];
    OK(codes("59020DC121872F", 0x7C4, d) == 1 && !strcmp(d[0].code, "U0121-87") && d[0].flags == (DG_F_NOW | DG_F_PENDING | DG_F_STORED), "UDS code: %s %d", d[0].code, d[0].flags);
    OK(codes("59020D", 0x7E0, d) == 0, "UDS none");
    OK(codes("5802403460D61161", 0x7D1, d) == 2 && !strcmp(d[0].code, "C0034") && !(d[0].flags & DG_F_NOW) && !strcmp(d[1].code, "U1611"), "KWP: %s %s", d[0].code, d[1].code);
    OK(codes("5801403480", 0x7D1, d) == 1 && !(d[0].flags & DG_F_NOW), "KWP chassis 80 is stored");
    OK(codes("58014034E0", 0x7D1, d) == 1 && (d[0].flags & DG_F_NOW), "KWP chassis E0 is active");
    OK(codes("5801030180", 0x7E0, d) == 1 && !strcmp(d[0].code, "P0301") && (d[0].flags & DG_F_NOW), "KWP engine 80 is active");
    OK(codes("43020301A123", 0x7E0, d) == 2 && !strcmp(d[1].code, "B2123"), "OBD: %s", d[1].code);
    OK(codes("7F1911", 0x7E0, d) == -1, "a refusal is no list of codes");
}

static void captures(const char *file)
{
    FILE *f = fopen(file, "r");
    char *b = malloc(1000000);
    size_t n = f ? fread(b, 1, 999999, f) : 0;
    if (f) fclose(f);
    b[n] = 0;
    char err[80] = "";
    g80j *j = g80j_parse(b, n, err, sizeof err);
    const g80j *c = g80j_get(j, "commands");
    OK(g80j_len(c) == 40, "captures: %zu commands %s", g80j_len(c), err);
    int seen[DG_NSIG] = { 0 }, values = 0;
    for (size_t i = 0; i < g80j_len(c); i++) {
        const char *k = g80j_key_at(c, i), *req = strrchr(k, '.') + 1;
        int hdr = (int)strtol(k, NULL, 16);
        const g80j *cases = g80j_get(c, k);
        for (size_t q = 0; q < g80j_len(cases); q++) {
            const g80j *v = g80j_get(g80j_at(cases, q), "v"), *r = g80j_get(g80j_at(cases, q), "r");
            char t[4096] = "";
            for (size_t x = 0; x < g80j_len(r); x++) { strcat(t, g80j_str(g80j_at(r, x), "")); strcat(t, "\r"); }
            dg_msg m;
            OK(dg_isotp(t, hdr + 8, &m) == 1, "%s case %zu does not assemble", k, q);
            for (int s = 0; s < DG_NSIG; s++) {
                const g80j *want = g80j_get(v, DG_SIGNALS[s].id);
                double got;
                if (!DG_SIGNALS[s].id[0] || DG_SIGNALS[s].hdr != hdr || strcmp(DG_SIGNALS[s].req, req) || !want) continue;
                int have = dg_value(&DG_SIGNALS[s], m.d, m.n, &got);
                seen[s]++;
                values++;
                if (g80j_kind(want) == G80J_STR) { char w[24]; dg_format(DG_SIGNALS[s].unit, got, 0, w, sizeof w); OK(have && w[0] == g80j_str(want, "")[0], "%s: %s, not %s", DG_SIGNALS[s].id, w, g80j_str(want, "")); }
                else OK(have && fabs(got - g80j_num(want, 1e9)) <= 0.002 + fabs(got) * 2e-3, "%s case %zu: %g, not %g", DG_SIGNALS[s].id, q, have ? got : -9999, g80j_num(want, 1e9));
            }
        }
    }
    for (int s = 0; s < DG_NSIG; s++) if (DG_SIGNALS[s].id[0] && strcmp(DG_SIGNALS[s].id, "G80_ODO_KM")) OK(seen[s], "%s was never checked", DG_SIGNALS[s].id);
    printf("captures: %d recorded values compared\n", values);
    g80j_free(j);
    free(b);
}

static void std(void)
{
    struct { const char *req, *ans; double v; } T[] = { { "010C", "410C1AF8", 1726 }, { "0105", "41057B", 83 }, { "0106", "410680", 0 }, { "0142", "4142370A", 14.09 }, { "0110", "41100190", 4 } };
    for (size_t i = 0; i < 5; i++) for (int s = 0; s < DG_NSIG; s++) if (!strcmp(DG_SIGNALS[s].req, T[i].req)) {
        uint8_t b[8]; double v = 0; int n = dg_hex(T[i].ans, b, sizeof b);
        OK(dg_value(&DG_SIGNALS[s], b, (size_t)n, &v) && fabs(v - T[i].v) < 0.01, "%s: %g", T[i].req, v);
        OK(!dg_value(&DG_SIGNALS[s], b, 2, &v), "%s: too short", T[i].req);
    }
    char t[32];
    dg_format(DG_U_C, 100, 1, t, sizeof t); OK(!strcmp(t, "212\xc2\xb0" "F"), "%s", t);
    dg_format(DG_U_BAR, 2.42696, 1, t, sizeof t); OK(!strcmp(t, "35 psi"), "%s", t);
    dg_format(DG_U_DEG, -0.01, 1, t, sizeof t); OK(!strcmp(t, "0.0\xc2\xb0"), "%s", t);
}

static void novalue(void)       /* the cluster of a 2017 car with the ignition off (the odometer is replaced): only the miles are a value */
{
    uint8_t b[32];
    int n = dg_hex("62B002D0000000FFA4000000001DF7", b, sizeof b);
    for (int s = 0; s < DG_NSIG; s++) {
        double v = -1;
        if (strcmp(DG_SIGNALS[s].req, "22B002")) continue;
        int have = dg_value(&DG_SIGNALS[s], b, (size_t)n, &v);
        if (!strcmp(DG_SIGNALS[s].id, "G80_ODO_MI")) OK(have && v == 7671, "miles: %g", v);
        if (!strcmp(DG_SIGNALS[s].id, "G80_ODO_KM") || !strcmp(DG_SIGNALS[s].id, "G80_FLI_VOL")) OK(!have, "%s: %g is no value", DG_SIGNALS[s].id, v);
    }
}

int main(int argc, char **argv)
{
    gate(); tp(); dtcs(); std(); novalue();
    captures(argc > 1 ? argv[1] : "tests/captures/g80_2018.json");
    printf("t_proto: %d checks, %d failed\n", checks, bad);
    return bad != 0;
}
