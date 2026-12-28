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
typedef struct { int echo, spaces, headers, hdr, cleared, engine, hiccup, ign; uint64_t t0; char line[80]; size_t n; char last[80]; } dg_sim;
void dg_sim_init(dg_sim *s);
size_t dg_sim_feed(dg_sim *s, const void *in, size_t n, char *out, size_t max);     /* what it answers */

/* dg_bt.c: the head unit's Bluetooth module (AT commands on /dev/ttyPCH0) */
enum { DG_BT_NONE, DG_BT_OPEN, DG_BT_LINKED };
typedef struct { char addr[16], name[64]; int idx, cod, likely; } dg_btdev;
typedef struct {
    int fd, state, p;               /* p: the dongle's place in the module's list (P0-P4), -1 none */
    long phone;                     /* the paused phone process, 0 none */
    int guard, guard_back;          /* the pipes to and from the guardian, which holds the phone app */
    int call, lost, prompt;         /* a call came in; the serial link went away; a pairing question */
    char prompt_line[160], resp[256];
    int resp_ok, resp_err;
    uint8_t in[4096]; size_t nin;
    uint8_t rx[8192]; size_t nrx;   /* serial data from the dongle */
    char lines[4096]; size_t nlines;/* answer lines of the running command */
} dg_bt;
int  dg_bt_open(dg_bt *b, char *err, size_t n);     /* pauses the phone app and takes the line; 0 or -1 with a sentence in err */
void dg_bt_close(dg_bt *b, int quick);              /* always gives the line back and wakes the phone app */
int  dg_bt_search(dg_bt *b, int secs, void (*found)(const dg_btdev *));
int  dg_bt_paired(dg_bt *b, dg_btdev *d, int max);  /* the module's list; idx = place */
int  dg_bt_pair(dg_bt *b, int inq, const char *addr, const char *pin, void (*code)(const char *));   /* place in the list, -1 wrong PIN / refused, DG_E... */
int  dg_bt_has_serial(dg_bt *b, int p);             /* 1 yes, 0 no, DG_E... */
int  dg_bt_connect(dg_bt *b, int p, int *why);      /* 0, or -1 with the module's reason */
int  dg_bt_unpair(dg_bt *b, int p);
int  dg_bt_write(dg_io *io, const void *b, size_t n);
int  dg_bt_read(dg_io *io, void *b, size_t max, int timeout_ms);
void dg_bt_rescue(void);                            /* wakes a phone app that an earlier run left paused */
void dg_bt_beat(dg_bt *b);                          /* tells the guardian that the engine is alive */
int  dg_bt_likely(const char *name);
#endif
