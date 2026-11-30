/* Run with: python tests/switches/run.py
 *
 * The switch registry, src/platform/switches.c, as a run has it. run.py
 * starts this with RECOMP_VBLANK_HZ=75, JSRF_CAM_LOG=0 and
 * JSRF_SETTINGS_FILE=/a/settings.cfg in the environment, and without
 * RECOMP_ACK_SLEEP_US, RECOMP_APU_XTLK_GAIN and JSRF_BLEND_LOG:
 *
 *   1. Eight threads reading at once, as the first reads of a run: each
 *      gets what the environment gave, and the table is read once (the
 *      thread sanitizer, tests/run_all.py --tsan, finds no race).
 *   2. Each kind: a FLAG given whatever it says, "0" too; a NUM's value, or
 *      its default when not given; a TEXT's value, or NULL.
 *   3. Read once: the environment changed after the first read changes
 *      nothing, and the value read is a copy.
 *   4. switches_put: the run's value and the environment's, a NUM's and a
 *      TEXT's; "" and NULL take it out, a NUM back to its default.
 *   5. After switches_seal, switches_put changes neither, and the log says
 *      so once (a RECOMP_CHECK); reads go on.
 *   6. The table: a switch's name, kind, default and what it does; and
 *      SW_COUNT, which run.py checks against switch_list.h's lines.
 */
#if !defined(_WIN32)
#define _POSIX_C_SOURCE 200112L    /* setenv */
#endif
#include <math.h>
#include <pthread.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "platform/switches.h"

#define THREADS 8

#if defined(_WIN32)
#  define env_set(name, value) _putenv_s(name, value)
#else
#  define env_set(name, value) setenv(name, value, 1)
#endif

static int s_failures;

static void check(int ok, const char *what)
{
    if (!ok && s_failures++ < 20) printf("switches: FAIL: %s\n", what);
}

static int same(const char *a, const char *b)
{
    return a && b ? !strcmp(a, b) : a == b;
}

/* 1. A thread's first reads, all at once. */
static volatile int s_go;
static int s_hz[THREADS], s_cam[THREADS];
static const char *s_file[THREADS];

static void *reader(void *arg)
{
    int i = (int)(size_t)arg;
    while (!__atomic_load_n(&s_go, __ATOMIC_ACQUIRE)) { }
    s_hz[i] = sw_int(SW_RECOMP_VBLANK_HZ);
    s_cam[i] = sw_given(SW_JSRF_CAM_LOG);
    s_file[i] = sw_text(SW_JSRF_SETTINGS_FILE);
    return NULL;
}

int main(void)
{
    pthread_t threads[THREADS];
    const char *file;
    int i, ok;

    /* 1 */
    for (i = 0; i < THREADS; i++)
        if (pthread_create(&threads[i], NULL, reader, (void *)(size_t)i) != 0) {
            printf("switches: no thread\n");
            return 1;
        }
    __atomic_store_n(&s_go, 1, __ATOMIC_RELEASE);
    for (i = 0; i < THREADS; i++) pthread_join(threads[i], NULL);
    ok = 1;
    for (i = 0; i < THREADS; i++)
        ok &= s_hz[i] == 75 && s_cam[i] == 1 && same(s_file[i], "/a/settings.cfg")
              && s_file[i] == s_file[0];
    check(ok, "the threads' first reads");

    /* 2 */
    check(sw_given(SW_JSRF_CAM_LOG), "a FLAG given as 0");
    check(sw_given(SW_RECOMP_VBLANK_HZ) && sw_int(SW_RECOMP_VBLANK_HZ) == 75
          && sw_num(SW_RECOMP_VBLANK_HZ) == 75.0 && same(sw_text(SW_RECOMP_VBLANK_HZ), "75"),
          "a NUM given");
    check(!sw_given(SW_RECOMP_ACK_SLEEP_US) && sw_int(SW_RECOMP_ACK_SLEEP_US) == 200,
          "a NUM's default");
    check(!sw_given(SW_RECOMP_APU_XTLK_GAIN) && fabs(sw_num(SW_RECOMP_APU_XTLK_GAIN) - 0.35) < 1e-9
          && sw_int(SW_RECOMP_APU_XTLK_GAIN) == 0, "a NUM's default, not a whole number");
    check(!sw_given(SW_JSRF_BLEND_LOG) && !sw_text(SW_JSRF_BLEND_LOG), "a TEXT not given");

    /* 3 */
    file = sw_text(SW_JSRF_SETTINGS_FILE);
    env_set("JSRF_SETTINGS_FILE", "/b/settings.cfg");
    env_set("JSRF_BLEND_LOG", "1");
    env_set("RECOMP_VBLANK_HZ", "50");
    check(sw_text(SW_JSRF_SETTINGS_FILE) == file && same(file, "/a/settings.cfg"),
          "a TEXT, after the environment changed");
    check(!sw_given(SW_JSRF_BLEND_LOG) && sw_int(SW_RECOMP_VBLANK_HZ) == 75,
          "the others, after the environment changed");
    switches_load();
    check(sw_int(SW_RECOMP_VBLANK_HZ) == 75, "switches_load again");

    /* 4 */
    switches_put(SW_JSRF_SETTINGS_FILE, "/c/settings.cfg");
    check(same(sw_text(SW_JSRF_SETTINGS_FILE), "/c/settings.cfg")
          && same(getenv("JSRF_SETTINGS_FILE"), "/c/settings.cfg"), "a TEXT put");
    check(same(file, "/a/settings.cfg"), "the value read before a put");
    switches_put(SW_JSRF_SETTINGS_FILE, "");
    check(!sw_given(SW_JSRF_SETTINGS_FILE) && !sw_text(SW_JSRF_SETTINGS_FILE)
          && (!getenv("JSRF_SETTINGS_FILE") || !*getenv("JSRF_SETTINGS_FILE")), "a TEXT put as \"\"");
    switches_put(SW_RECOMP_ACK_SLEEP_US, "350");
    check(sw_given(SW_RECOMP_ACK_SLEEP_US) && sw_int(SW_RECOMP_ACK_SLEEP_US) == 350
          && sw_num(SW_RECOMP_ACK_SLEEP_US) == 350.0, "a NUM put");
    switches_put(SW_RECOMP_ACK_SLEEP_US, NULL);
    check(!sw_given(SW_RECOMP_ACK_SLEEP_US) && sw_int(SW_RECOMP_ACK_SLEEP_US) == 200
          && !getenv("RECOMP_ACK_SLEEP_US"), "a NUM put as NULL: its default");
    switches_put(SW_JSRF_CAM_LOG, NULL);
    check(!sw_given(SW_JSRF_CAM_LOG) && !getenv("JSRF_CAM_LOG"), "a FLAG put as NULL");
    switches_put(SW_JSRF_CAM_LOG, "1");
    check(sw_given(SW_JSRF_CAM_LOG) && same(getenv("JSRF_CAM_LOG"), "1"), "a FLAG put");

    /* 5 */
    switches_seal();
    fflush(stdout);
    switches_put(SW_JSRF_CAM_LOG, NULL);
    switches_put(SW_RECOMP_VBLANK_HZ, "30");
    check(sw_given(SW_JSRF_CAM_LOG) && same(getenv("JSRF_CAM_LOG"), "1")
          && sw_int(SW_RECOMP_VBLANK_HZ) == 75, "a put after the seal");

    /* 6 */
    check(same(switch_name(SW_RECOMP_VBLANK_HZ), "RECOMP_VBLANK_HZ")
          && switch_kind(SW_RECOMP_VBLANK_HZ) == SW_KIND_NUM
          && same(switch_default(SW_RECOMP_VBLANK_HZ), "60")
          && switch_about(SW_RECOMP_VBLANK_HZ) && *switch_about(SW_RECOMP_VBLANK_HZ),
          "a NUM in the table");
    check(switch_kind(SW_JSRF_CAM_LOG) == SW_KIND_FLAG && !switch_default(SW_JSRF_CAM_LOG)
          && switch_kind(SW_JSRF_SETTINGS_FILE) == SW_KIND_TEXT && !switch_default(SW_JSRF_SETTINGS_FILE),
          "a FLAG and a TEXT in the table");
    printf("switches: %d in the table\n", (int)SW_COUNT);

    if (s_failures) {
        printf("switches: %d failed\n", s_failures);
        return 1;
    }
    printf("switches: all cases pass\n");
    return 0;
}
