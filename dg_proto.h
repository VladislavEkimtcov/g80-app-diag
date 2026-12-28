/* dg_proto.h: the parts of the diagnostics that only calculate: what may be sent, ISO-TP, fault codes, live values.
 * No I/O here, so tests/t_proto.c can check all of it against answers recorded on real cars. */
#ifndef DG_PROTO_H
#define DG_PROTO_H
#include <stddef.h>
#include <stdint.h>

typedef enum { DG_U_NUM, DG_U_NUM2, DG_U_C, DG_U_KMH, DG_U_BAR, DG_U_PSI, DG_U_KPA, DG_U_PCT, DG_U_V, DG_U_RPM, DG_U_DEG, DG_U_MS,
               DG_U_NM, DG_U_GS, DG_U_KM, DG_U_MI, DG_U_L, DG_U_YESNO, DG_U_ONOFF, DG_U_GEARSEL } dg_unit;

typedef struct {
    int page, hdr;                  /* hdr: 11-bit id of the module; it answers on hdr + 8 */
    const char *req, *id, *name;    /* req: hex, e.g. "22E001" */
    int bix, len, sign, lsb;
    double mul, div, add;
    dg_unit unit;
    double min, max;                /* both 0: no limits */
} dg_signal;

/* ---- what may be sent: the only gate. Everything that goes to the car passes it (dg_elm.c). */
enum { DG_READ = 0, DG_CLEAR = 1 };     /* DG_CLEAR: the user confirmed clearing codes, for this one request */
int dg_allowed(const uint8_t *req, size_t n, int mode);

/* ---- ISO-TP: one answer from the lines an ELM327 prints with headers on and spaces off. */
#define DG_MAXMSG 512
typedef struct { uint8_t d[DG_MAXMSG]; size_t n; int pending, nodata, error; } dg_msg;
/* text: all lines of the reply; rx: the id to take. Returns 1 with a complete message, 0 none, -1 broken (gap, short).
 * out->pending: the module said "wait" (7F xx 78). out->nodata / error: what the adapter said instead. */
int dg_isotp(const char *text, int rx, dg_msg *out);

/* ---- fault codes */
enum { DG_DTC_KWP = 1, DG_DTC_UDS = 2, DG_DTC_OBD = 3 };    /* 1 and 2 as in the factory's own scanner */
enum { DG_F_NOW = 1, DG_F_PENDING = 2, DG_F_STORED = 4, DG_F_LAMP = 8, DG_F_PERMANENT = 16 };
typedef struct { char code[12]; int proto, status, flags; } dg_dtc;    /* "P0301", "C1611-87" (UDS failure type) */
void dg_dtc_name(int hi, int lo, char out[6]);
/* Codes in an answer (59 02, 58, 43/47/4A). hdr: engine and gearbox use another "active" limit. Returns the count, -1: not such an answer. */
int dg_dtcs(const uint8_t *d, size_t n, int hdr, dg_dtc *out, int max);
const char *dg_failure_type(int ftb);   /* the text for a UDS failure type byte, or NULL */
const char *dg_nrc(int code);           /* the text for a negative response code */

/* ---- live values */
/* 1 and *v; 0: this answer has no value for s (not the answer to s->req, too short, outside the limits). */
int dg_value(const dg_signal *s, const uint8_t *d, size_t n, double *v);
/* A value as text in metric or US units. */
void dg_format(dg_unit u, double v, int us, char *out, size_t len);
double dg_convert(dg_unit u, double v, int us, const char **suffix, int *decimals);

int dg_hex(const char *s, uint8_t *out, size_t max);    /* bytes, or -1 */
#endif
