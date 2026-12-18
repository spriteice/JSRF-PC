/* Run with: python tests/restart/run.py
 *
 * The restart without the game: port/restart.c's recomp_restart_self as it
 * is, linked (run.py). The first run opens files the ways the engine does
 * and restarts; the second, with RESTART_TEST_RUN=2 in its environment, says
 * what came across. Both write to standard output, which the second run must
 * still have.
 */
#define _GNU_SOURCE 1
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#  include <windows.h>
#  include <wchar.h>
#else
#  include <fcntl.h>
#  include <unistd.h>
#endif
#include "restart.h"
#include "platform/switches.h"

#include "platform/xbox_winnt.h"
static void ignore_log(const char *format, ...) { (void)format; }
#define xbox_log(level, category, ...) ignore_log(__VA_ARGS__)
#include "guest_exit.h"
#undef xbox_log

static int sound_stopped;
static void check_output(void) { if (sound_stopped == 1) puts("output stopped"); }
void mcpx_apu_stop_output(void) { sound_stopped = 1; }
void mcpx_apu_restore_output(void) { sound_stopped = sound_stopped ? 0 : -1; }
void developer_restart(void) { }
void playback_restart(void) { }

/* RESTART_TEST_LOOP: as where close_range is missing (glibc has it from
 * 2.34, and Linux before 5.11 answers it with ENOSYS), so the restart marks
 * each descriptor in turn. This one is linked in place of the C library's. */
#if defined(RESTART_TEST_LOOP) && defined(CLOSE_RANGE_CLOEXEC)
int close_range(unsigned int first, unsigned int last, int flags)
{
    (void)first; (void)last; (void)flags;
    errno = ENOSYS;
    return -1;
}
#endif

static int matches(const char *name, const char *value)
{
    const char *v = getenv(name);
    return v && !strcmp(v, value);
}

static int child_switches(void)
{
    if (!matches("JSRF_PLAY_EXTRA", "keep=me")
        || !matches("RECOMP_FULLSCREEN", "0") || !matches("RECOMP_MINIMIZED", "1")
        || getenv("JSRF_RECORD") || getenv("JSRF_START_PHOTO") || getenv("RECOMP_GL_PROFILE")) return 0;
#if defined(_WIN32)
    wchar_t text[32];
    if (!GetEnvironmentVariableW(L"JSRF_PLAY", text, 32) || wcscmp(text, L"new path=\u96ea")) return 0;
    return GetEnvironmentVariableW(L"RESTART_TEST_TEXT", text, 32) == 3
        && !wcscmp(text, L"\u96ea=\u00e9") && matches("Recomp_Fullscreen", "0");
#else
    return matches("JSRF_PLAY", "new path=\u96ea") && matches("Recomp_Fullscreen", "mixed")
        && matches("RESTART_TEST_TEXT", "\u96ea=\u00e9");
#endif
}

static int parent_switches(void)
{
    const char *record = switch_restart_change(SW_JSRF_RECORD);
    return matches("JSRF_PLAY", "old") && matches("JSRF_RECORD", "1")
        && matches("RECOMP_GL_PROFILE", "1") && !getenv("RECOMP_MINIMIZED")
        && matches("JSRF_START_PHOTO", "1") && !switch_restart_change(SW_JSRF_START_PHOTO)
        && !switch_restart_change(SW_JSRF_PLAY) && record && !*record;
}

#if defined(_WIN32)

/* A file from the C library, which makes it inheritable: xbox_kernel.log. */
static int first(const char *dir)
{
    char path[1024], pid[16];
    snprintf(path, sizeof path, "%s\\log.txt", dir);
    if (!fopen(path, "w")) return perror("fopen"), 1;
    snprintf(pid, sizeof pid, "%lu", GetCurrentProcessId());
    SetEnvironmentVariableA("RESTART_TEST_PARENT", pid);
    SetEnvironmentVariableA("RESTART_TEST_RUN", "2");
    recomp_restart_self();
    printf("FAIL first run: the restart did not happen\n");
    return 1;
}

/* Once the first run has ended, its file can be deleted -- unless the new
 * run was handed it, as Purge shaders once found. */
static int second(const char *dir)
{
    char path[1024], pid[16];
    HANDLE parent;
    if (GetEnvironmentVariableA("RESTART_TEST_PARENT", pid, sizeof pid)
        && (parent = OpenProcess(SYNCHRONIZE, FALSE, strtoul(pid, NULL, 10))) != NULL) {
        WaitForSingleObject(parent, 10000);
        CloseHandle(parent);
    }
    snprintf(path, sizeof path, "%s\\log.txt", dir);
    if (!DeleteFileA(path)) {
        printf("FAIL second run: the first run's file came across (error %lu)\n", GetLastError());
        return 1;
    }
    printf("second run: nothing came across\n");
    return 0;
}

#else
#if defined(__linux__)
#  include <sys/mman.h>     /* memfd_create */
#endif

/* Far past any descriptor the C library would pick next. */
#define FAR_FD 200

/* A file from fopen (xbox_kernel.log), one from open (the game's files), a
 * memfd on Linux (the guest memory), and one far up. With fail, the restart
 * cannot start the program, and every one must still be open after it. */
static int first(const char *dir, int fail)
{
    static char *missing[] = { "/nonexistent/jsrf_recomp", NULL };
    char path[1024];
    int fds[4], n = 0, i;
    FILE *f;
    snprintf(path, sizeof path, "%s/log.txt", dir);
    if (!(f = fopen(path, "w"))) return perror("fopen"), 1;
    fds[n++] = fileno(f);
    snprintf(path, sizeof path, "%s/game.bin", dir);
    if ((fds[n] = open(path, O_RDWR | O_CREAT, 0644)) < 0) return perror("open"), 1;
    n++;
#if defined(__linux__)
    if ((fds[n] = memfd_create("guest", 0)) < 0) return perror("memfd_create"), 1;
    n++;
#endif
    if (dup2(fds[0], FAR_FD) < 0) return perror("dup2"), 1;
    fds[n++] = FAR_FD;
#if defined(__GLIBC__) && defined(CLOSE_RANGE_CLOEXEC) && !defined(RESTART_TEST_LOOP)
    printf("first run: marked by close_range\n");
#else
    printf("first run: marked one at a time\n");
#endif
    setenv("RESTART_TEST_RUN", "2", 1);
    if (fail) restart_init(missing);
    recomp_restart_self();
    if (!fail) {
        printf("FAIL first run: the restart did not happen\n");
        return 1;
    }
    for (i = 0; i < n; i++)
        if (fcntl(fds[i], F_GETFD) < 0) {
            printf("FAIL first run: descriptor %d closed by a restart that failed\n", fds[i]);
            return 1;
        }
    if (sound_stopped || !parent_switches()) return 1;
    printf("first run: all still open\n");
    return 0;
}

static int second(const char *dir)
{
    long fd, max = sysconf(_SC_OPEN_MAX);
    int bad = 0;
    (void)dir;
    for (fd = 3; fd < max; fd++)
        if (fcntl((int)fd, F_GETFD) >= 0) {
            printf("FAIL second run: descriptor %ld came across\n", fd);
            bad = 1;
        }
    if (!bad) printf("second run: nothing came across\n");
    return bad;
}

#endif

int main(int argc, char **argv)
{
    const char *dir = getenv("RESTART_TEST_DIR"), *run = getenv("RESTART_TEST_RUN");
    const char *c = argc > 1 ? argv[1] : "";
    if (!strcmp(c, "firmware") || !strcmp(c, "shutdown")) {
        atexit(check_output);
        atexit(mcpx_apu_stop_output);
        if (!strcmp(c, "firmware")) xbox_HalReturnToFirmware(0);
        else xbox_HalInitiateShutdown();
        return 1;
    }
    if (!dir) {
        fprintf(stderr, "no RESTART_TEST_DIR\n");
        return 2;
    }
    if (run && !strcmp(run, "2"))
        return child_switches() && !strcmp(c, "restart") ? second(dir) : 1;
    switches_restart(SW_RECOMP_GL_PROFILE, NULL);
    switches_seal();
    switches_restart(SW_JSRF_RECORD, NULL);
    switches_restart(SW_JSRF_RECORD, "2");
    switches_restart(SW_JSRF_PLAY, "discard");
    recomp_restart_self();    /* before restart_init: cancel only this attempt */
    if (sound_stopped || !parent_switches()) return 1;
    restart_init(argv);
    switches_restart(SW_JSRF_PLAY, "new path=\u96ea");
    switches_restart(SW_JSRF_START_PHOTO, "");
    switches_restart(SW_RECOMP_FULLSCREEN, "0");
    switches_restart(SW_RECOMP_MINIMIZED, "1");
    if (!matches("JSRF_PLAY", "old") || getenv("RECOMP_MINIMIZED")
        || strcmp(sw_text(SW_JSRF_PLAY), "old")) return 1;
#if defined(_WIN32)
    if (!strcmp(c, "restart")) return first(dir);
#else
    if (!strcmp(c, "restart")) return first(dir, 0);
    if (!strcmp(c, "failed")) return first(dir, 1);
#endif
    fprintf(stderr, "no case %s\n", c);
    return 2;
}
