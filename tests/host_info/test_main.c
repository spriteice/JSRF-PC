#define _POSIX_C_SOURCE 200809L
/* tests/host_info: src/platform/host_info.c's lines, driven by run.py.
 *
 *   test switches                 the [RUN] line's switches, from a few
 *                                 environments of the test's making
 *   test power <root> <game> <renderer>
 *                                 the [HOST] line's power state, from the
 *                                 files under root, for those thread ids
 *   test report                   three [HOST] lines, and how many had
 *                                 their power state read on this thread
 */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "platform/host_info.h"
#include "platform/recomp_log.h"
#include "platform/switches.h"

static int switches(void)
{
    switches_load();
    if (sw_given(SW_JSRF_SETTINGS_FILE)) switches_put(SW_RECOMP_LOCK_WATCH, "0");
    switches_seal();
    if (sw_given(SW_JSRF_SETTINGS_FILE)) {
        /* Neither a changed value nor a late addition belongs on [RUN]. */
#if defined(_WIN32)
        _putenv_s("JSRF_SETTINGS_FILE", "changed");
        _putenv_s("RECOMP_ACK_SLEEP_US", "500");
#else
        setenv("JSRF_SETTINGS_FILE", "changed", 1);
        setenv("RECOMP_ACK_SLEEP_US", "500", 1);
#endif
    }
    recomp_log_start(1);
    host_info_start();
    recomp_log_end();
    return 0;
}

static int report(void)
{
    int i;
    for (i = 0; i < 3; i++)
        host_info_report("[HOST] ");
    printf("report: %ld of 3\n", host_info_power_samples());
    return 0;
}

int main(int argc, char **argv)
{
    if (argc == 2 && !strcmp(argv[1], "switches"))
        return switches();
    if (argc == 2 && !strcmp(argv[1], "report"))
        return report();
    if (argc == 5 && !strcmp(argv[1], "power")) {
        long tids[HOST_THREADS];
        char out[1024];
        tids[HOST_THREAD_GAME] = atol(argv[3]);
        tids[HOST_THREAD_RENDERER] = atol(argv[4]);
        host_info_power_linux(argv[2], tids, out, sizeof out);
        printf("%s\n", out);
        return 0;
    }
    fprintf(stderr, "usage: test switches | test power <root> <game> <renderer> | test report\n");
    return 2;
}
