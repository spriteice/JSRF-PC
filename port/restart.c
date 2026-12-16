/* The engine starting itself again (restart.h): File > Restart in the
 * in-game menu, and the settings that take one. Apart from port/main.c,
 * which doesn't link without the generated code, so that tests/restart
 * links it. */
#define _GNU_SOURCE 1
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#if defined(_WIN32)
#include <windows.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include "platform/recomp_log.h"
#include "restart.h"

/* Kept so the process can relaunch itself. Changing the render resolution
 * means rebuilding every render target, the depth buffer and the texture
 * cache, all of which are sized once at startup -- so the menu stores the
 * choice and comes back through here rather than tearing the renderer down
 * underneath a frame in flight. */
static char **restart_argv;

void restart_init(char **argv)
{
    restart_argv = argv;
}

/* A restart hands the new run this run's standard handles -- the launchers'
 * log, or a console -- and nothing else it has open, which the new run would
 * keep, unused, for its life: on Windows every file the C library opened
 * (xbox_kernel.log among them), as it makes them inheritable, and elsewhere
 * every descriptor (the guest memory's memfd, the game's files). */
#if defined(_WIN32)
#define RESTART_STD_HANDLES 3   /* input, output and error */
/* The standard handles in si listed for CreateProcessW, each once and made
 * inheritable, as the list wants; keep holds them until the call. How many,
 * 0 for none (and no list), -1 if the list could not be made. */
static int restart_handle_list(STARTUPINFOEXW *si, HANDLE keep[RESTART_STD_HANDLES])
{
    const HANDLE std[RESTART_STD_HANDLES] = { si->StartupInfo.hStdInput,
                                              si->StartupInfo.hStdOutput,
                                              si->StartupInfo.hStdError };
    SIZE_T size = 0;
    int n = 0, i, j;
    for (i = 0; i < RESTART_STD_HANDLES; i++) {
        if (!std[i] || std[i] == INVALID_HANDLE_VALUE) continue;
        for (j = 0; j < n && keep[j] != std[i]; j++) { }
        if (j == n && SetHandleInformation(std[i], HANDLE_FLAG_INHERIT, HANDLE_FLAG_INHERIT))
            keep[n++] = std[i];
    }
    if (!n) return 0;
    InitializeProcThreadAttributeList(NULL, 1, 0, &size);
    if (!(si->lpAttributeList = malloc(size))) return -1;
    if (InitializeProcThreadAttributeList(si->lpAttributeList, 1, 0, &size)) {
        if (UpdateProcThreadAttribute(si->lpAttributeList, 0, PROC_THREAD_ATTRIBUTE_HANDLE_LIST,
                                      keep, (SIZE_T)n * sizeof keep[0], NULL, NULL)) {
            si->StartupInfo.cb = sizeof *si;
            return n;
        }
        DeleteProcThreadAttributeList(si->lpAttributeList);
    }
    free(si->lpAttributeList);
    si->lpAttributeList = NULL;
    return -1;
}
#else
/* Every descriptor above the standard three closed by execv. Marked rather
 * than closed, so that a failed execv leaves this run as it was: glibc's
 * close_range (2.34, on Linux 5.11 and later) marks them in one call, and
 * otherwise each open one is marked in turn. */
static void restart_close_on_exec(void)
{
    long fd, max;
#if defined(__GLIBC__) && defined(CLOSE_RANGE_CLOEXEC)
    if (close_range(STDERR_FILENO + 1, ~0U, CLOSE_RANGE_CLOEXEC) == 0) return;
#endif
    max = sysconf(_SC_OPEN_MAX);
    for (fd = STDERR_FILENO + 1; fd < max; fd++) {
        int flags = fcntl((int)fd, F_GETFD);
        if (flags >= 0) fcntl((int)fd, F_SETFD, flags | FD_CLOEXEC);
    }
}
#endif

void recomp_restart_self(void);
void recomp_restart_self(void)
{
    if (!restart_argv || !restart_argv[0]) return;
    /* A recording or a play ends here, as the new run doesn't run this one's
     * exit (port/playback.c). */
    { extern void playback_restart(void); playback_restart(); }
    { extern void developer_restart(void); developer_restart(); }
    fflush(stdout);
    /* What the rings hold, written before the next run starts on the same
     * log; if it can't start, this run's lines go on, each at once. */
    recomp_log_end();
#if defined(_WIN32)
    /* _execv would split a path with spaces in it ("JSRF - Jet Set Radio
     * Future (USA)") into several arguments: start the same command line
     * again, on the same console and log, and end this process. */
    {
        STARTUPINFOEXW si;
        PROCESS_INFORMATION pi;
        wchar_t exe[MAX_PATH];
        HANDLE keep[RESTART_STD_HANDLES];
        int n;
        ZeroMemory(&si, sizeof si);
        si.StartupInfo.cb = sizeof si.StartupInfo;
        si.StartupInfo.dwFlags = STARTF_USESTDHANDLES;
        si.StartupInfo.hStdInput  = GetStdHandle(STD_INPUT_HANDLE);
        si.StartupInfo.hStdOutput = GetStdHandle(STD_OUTPUT_HANDLE);
        si.StartupInfo.hStdError  = GetStdHandle(STD_ERROR_HANDLE);
        if ((n = restart_handle_list(&si, keep)) >= 0
            && GetModuleFileNameW(NULL, exe, MAX_PATH)
            && CreateProcessW(exe, GetCommandLineW(), NULL, NULL, n > 0,
                              n > 0 ? EXTENDED_STARTUPINFO_PRESENT : 0, NULL, NULL,
                              &si.StartupInfo, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
            ExitProcess(0);
        }
        recomp_log_i(RL_ERROR, WIN, " could not relaunch (error %lu)\n", GetLastError());
        if (n > 0) {
            DeleteProcThreadAttributeList(si.lpAttributeList);
            free(si.lpAttributeList);
        }
    }
#else
    restart_close_on_exec();
    execv(restart_argv[0], restart_argv);  /* only returns on failure */
    recomp_log_i(RL_ERROR, WIN, " could not relaunch: %s\n", strerror(errno));
#endif
}
