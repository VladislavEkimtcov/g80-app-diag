/* dg_io.h: a byte line to the dongle (Bluetooth, USB cable, demo), and the dongle session on it. Engine process only: calls block,
 * at most for the time given, and come back early with DG_EABORT when the app has sent the next order. */
#ifndef DG_IO_H
#define DG_IO_H
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include "dg_proto.h"

enum { DG_OK = 0, DG_ETIME = -1, DG_ELOST = -2, DG_EABORT = -3, DG_EIO = -4, DG_EDENY = -5 };

typedef struct dg_io dg_io;
struct dg_io {
    int (*write)(dg_io *io, const void *b, size_t n);               /* 0 or DG_E... */
    int (*read)(dg_io *io, void *b, size_t max, int timeout_ms);    /* bytes (> 0) or DG_E... */
    void *ctx;
};

/* dg_engine.c */
uint64_t dg_now(void);                      /* ms, monotonic */
int dg_wait(int fd, int timeout_ms);        /* 1 readable, 0 time over, DG_EABORT: an order waits. fd < 0: just wait */
void dg_trace(const char *dir, const void *b, size_t n);    /* the trace file, when one is open */

/* dg_elm.c: ELM327 and compatible */
typedef struct {
    dg_io *io;
    int hdr, dirty, lost_in_a_row;
    char adapter[48], volt[16];
} dg_elm;
int dg_elm_open(dg_elm *e, dg_io *io);      /* resets and sets up the dongle; DG_OK, or DG_EIO: it does not talk like an ELM327 */
int dg_elm_volt(dg_elm *e);                 /* reads the voltage at the plug into e->volt */
/* One request to one module. req passes dg_allowed. Returns 1 answer in out; 0 no answer; DG_E... */
int dg_ask(dg_elm *e, int hdr, const char *req, dg_msg *out, int mode);

/* dg_sim.c: a dongle in a made-up G80, for the demo and the tests */
typedef struct { int echo, spaces, headers, hdr, cleared, engine, hiccup, ign, dies; uint64_t t0, offat; char line[80]; size_t n; char last[80]; } dg_sim;
void dg_sim_init(dg_sim *s);
size_t dg_sim_feed(dg_sim *s, const void *in, size_t n, char *out, size_t max);     /* what it answers */

/* dg_bt.c: the dongle by Bluetooth, through the launcher */
enum { DG_BT_NONE, DG_BT_OPEN, DG_BT_LINKED };
typedef struct { char addr[16], name[64]; int cod, likely; } dg_btdev;
typedef struct {
    int state, fd;                  /* fd: the connected dongle, bytes in and out */
    int over; char why[24];         /* it ended without us: call, screen, idle, link, ... */
    char done[160];                 /* the last answer */
    void (*found)(const dg_btdev *);
    char want[16]; int seen;        /* a search ends as soon as this one is there */
    void (*code)(const char *);
} dg_bt;
void dg_bt_event(dg_bt *b, const char *line);       /* a line from the launcher, without its "bt " */
int  dg_bt_open(dg_bt *b, char *err, size_t n);     /* DG_OK, DG_EABORT, or DG_EIO with a sentence in err */
void dg_bt_close(dg_bt *b);                         /* the phone goes on */
int  dg_bt_search(dg_bt *b, int secs, const char *want, void (*found)(const dg_btdev *), int *why);
int  dg_bt_known(dg_bt *b, void (*found)(const dg_btdev *));
/* DG_OK and the launcher's word in r: ok, pin (wrong PIN), full, unknown, timeout, refused <n>, failed */
int  dg_bt_pair(dg_bt *b, const char *addr, const char *pin, void (*code)(const char *), char *r, size_t max);
int  dg_bt_has_serial(dg_bt *b, const char *addr);  /* 1 yes, 0 no, DG_E... */
int  dg_bt_connect(dg_bt *b, const char *addr, char *r, size_t max);     /* DG_OK: b->fd is the dongle; DG_EIO: r says why */
void dg_bt_forget(dg_bt *b, const char *addr);
int  dg_bt_likely(const char *name, int cod);      /* 2 an OBD dongle, 1 maybe, 0 no */
void dg_bt_say(const char *cmd);                    /* dg_engine.c: a line for the launcher */
void dg_events(int timeout_ms);                     /* dg_engine.c: takes in what the app sends, also while an order waits */
#endif
