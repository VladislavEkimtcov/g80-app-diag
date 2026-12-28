/* dg_engine.h: the engine process (all talking to the dongle and the car) and the modules both sides know. */
#ifndef DG_ENGINE_H
#define DG_ENGINE_H
/* Starts the engine; returns the socket to it (lines, fields separated by tabs), -1 on error. Call before anything opens X. */
int dg_engine_start(const char *dir);

typedef struct { int hdr; const char *name, *what; int pt; } dg_module;
/* Ids: E = the car's own scanner (what the factory remote scan asks), C = answers recorded on a 2017/2018 G80, O = other Hyundai/Kia/Genesis cars. */
static const dg_module DG_MODULES[] = {
    { 0x7E0, "Engine", "ECM", 1 },                      /* E C */
    { 0x7E1, "Transmission", "TCM", 1 },                /* E C */
    { 0x7D1, "Brakes and stability", "ABS/ESC", 0 },    /* E C */
    { 0x7D2, "Airbags", "ACU", 0 },                     /* O */
    { 0x7D4, "Power steering", "MDPS", 0 },             /* E C */
    { 0x7D5, "Parking brake", "EPB", 0 },               /* E */
    { 0x7D3, "Suspension", "ECS", 0 },                  /* E */
    { 0x7D6, "Tire pressure", "TPMS", 0 },              /* E C */
    { 0x7D0, "Cruise radar", "SCC", 0 },                /* E O */
    { 0x7C4, "Lane camera", "LKAS", 0 },                /* E O */
    { 0x740, "All-wheel drive", "AWD", 0 },             /* C */
    { 0x770, "Body electronics", "IGPM", 0 },           /* C */
    { 0x7A0, "Body control", "BCM", 0 },                /* O */
    { 0x7C6, "Instrument cluster", "CLU", 0 },          /* C */
    { 0x7B3, "Climate control", "FATC", 0 },            /* E O */
    { 0x7B1, "Parking assist", "PAS", 0 },              /* O */
    { 0x7B7, "Blind spot radar", "BSD", 0 },            /* O */
};
#define DG_NMOD ((int)(sizeof DG_MODULES / sizeof DG_MODULES[0]))
#endif
