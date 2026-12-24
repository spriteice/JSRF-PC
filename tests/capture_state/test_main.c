/* One checkpoint's pass: <presents> pictures shown, and the first <waits> of
 * its two waits for the GPU done. Each picture read back is a line. */
#include <stdio.h>
#include <stdlib.h>
#include "capture.h"

extern void capture_present(int (*write_rgb)(const char *));

static int waits;

int xbox_capture_drain(void)
{
    return waits-- > 0;
}

/* The sound's interval isn't this test's (tests/apu_capture_stop). */
int apu_capture_start(void)
{
    return 0;
}

int apu_capture_pass(uint32_t tick, FILE *out)
{
    (void)tick;
    (void)out;
    return 0;
}

static int picture(const char *path)
{
    (void)path;
    puts("picture");
    fflush(stdout); /* a capture that stops leaves without flushing */
    return 1;
}

int main(int argc, char **argv)
{
    enum { TICK = 7 };
    if (argc != 3) return EXIT_FAILURE;
    int presents = atoi(argv[1]);
    waits = atoi(argv[2]);
    capture_begin(TICK);
    for (int i = 0; i < presents; i++)
        capture_present(picture);
    capture_end(TICK);
    return EXIT_SUCCESS;
}
