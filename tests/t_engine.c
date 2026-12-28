/* t_engine.c: the engine process on a terminal: lines from stdin go to it, its lines come out. For tests/test_bt.py. */
#include "../dg_engine.h"
#include <errno.h>
#include <poll.h>
#include <unistd.h>
int main(int argc, char **argv)
{
    int f = dg_engine_start(argc > 1 ? argv[1] : ".");
    char b[4096];
    struct pollfd p[2] = { { 0, POLLIN, 0 }, { f, POLLIN, 0 } };
    while (f >= 0 && poll(p, 2, -1) >= 0) {
        ssize_t n;
        if (p[0].revents) { n = read(0, b, sizeof b); if (n <= 0 || write(f, b, (size_t)n) != n) break; }
        if (p[1].revents) { n = read(f, b, sizeof b); if (n == 0) return 3; if (n > 0 && write(1, b, (size_t)n) != n) break; }
    }
    return 0;
}
