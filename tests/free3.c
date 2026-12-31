/* Loaded into the app by run_ui.sh (macOS): frees number 3 before main(). Some systems keep a socket of their own there, others do not, and then the
 * app's first socket gets that number and the SDK takes it for the launcher's line (GitHub, 2026-12-31). The tests always run the second way. */
#include <unistd.h>
__attribute__((constructor)) static void free3(void) { close(3); }
