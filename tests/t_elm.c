/* t_elm.c: the demo dongle as a filter (stdin -> stdout), for bt_sim.py of g80-platform. */
#include "../dg_io.h"
#include <stdlib.h>
#include <time.h>
#include <unistd.h>
uint64_t dg_now(void) { struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t); return (uint64_t)t.tv_sec * 1000 + (uint64_t)t.tv_nsec / 1000000; }
int main(void)
{
    dg_sim s;
    char i[1024], o[16384];
    ssize_t n;
    dg_sim_init(&s);
    if (getenv("G80_SIM_DIES")) s.dies = atoi(getenv("G80_SIM_DIES"));     /* ms */
    while ((n = read(0, i, sizeof i)) > 0) { size_t k = dg_sim_feed(&s, i, (size_t)n, o, sizeof o); if (k && write(1, o, k) < 0) return 1; }
    return 0;
}
