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
#include <wchar.h>
#else
#include <errno.h>
#include <fcntl.h>
#include <unistd.h>
#endif
#include "platform/recomp_log.h"
#include "platform/switches.h"
#include "restart.h"
#include "apu/apu.h"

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
/* Every descriptor above the standard three closed by execve. Marked rather
 * than closed, so that a failed execve leaves this run as it was: glibc's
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

/* Keep the native environment intact, including entries unknown to the
 * engine. Only a switch with a pending change replaces inherited entries. */
#if defined(_WIN32)
static int name_length(const wchar_t *entry)
{
    /* A drive's current directory has a name like "=C:". */
    const wchar_t *eq = wcschr(entry + (*entry == L'='), L'=');
    return eq ? (int)(eq - entry) : (int)wcslen(entry);
}

static int by_name(const void *left, const void *right)
{
    const wchar_t *a = *(const wchar_t *const *)left;
    const wchar_t *b = *(const wchar_t *const *)right;
    return CompareStringOrdinal(a, name_length(a), b, name_length(b), TRUE) - CSTR_EQUAL;
}

static wchar_t *restart_environment(void)
{
    wchar_t *base = GetEnvironmentStringsW(), *p, *block = NULL;
    const wchar_t **entries;
    size_t count = 0, i, j, size = 1;
    wchar_t *changes[SW_COUNT] = { NULL };
    int s;
    if (!base) return NULL;
    for (p = base; *p; p += wcslen(p) + 1) count++;
    entries = malloc((count + SW_COUNT) * sizeof *entries);
    if (!entries) goto done;
    count = 0;
    for (p = base; *p; p += wcslen(p) + 1) entries[count++] = p;
    for (s = 0; s < SW_COUNT; s++) {
        const char *value = switch_restart_change(s);
        const char *name = switch_name(s);
        int n, v;
        if (!value) continue;
        n = MultiByteToWideChar(CP_UTF8, 0, name, -1, NULL, 0);
        v = MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, NULL, 0);
        if (!n || !v) goto done;
        p = changes[s] = malloc(((size_t)n + v) * sizeof *p);
        if (!p) goto done;
        if (!MultiByteToWideChar(CP_UTF8, 0, name, -1, p, n)) goto done;
        p[n - 1] = L'=';
        if (!MultiByteToWideChar(CP_UTF8, MB_ERR_INVALID_CHARS, value, -1, p + n, v)) goto done;
        for (i = j = 0; i < count; i++)
            if (CompareStringOrdinal(entries[i], name_length(entries[i]), p, n - 1, TRUE) != CSTR_EQUAL)
                entries[j++] = entries[i];
        count = j;
        if (*value) entries[count++] = p;
    }
    qsort(entries, count, sizeof *entries, by_name);
    for (i = 0; i < count; i++) size += wcslen(entries[i]) + 1;
    block = calloc(size + 1, sizeof *block);
    if (!block) goto done;
    p = block;
    for (i = 0; i < count; i++) {
        size_t len = wcslen(entries[i]) + 1;
        memcpy(p, entries[i], len * sizeof *p);
        p += len;
    }
done:
    for (s = 0; s < SW_COUNT; s++) free(changes[s]);
    free(entries);
    FreeEnvironmentStringsW(base);
    return block;
}
#else
static char **restart_environment(void)
{
    size_t count = 0, bytes = 0, i, j;
    char **entries, *p;
    int s;
    while (environ && environ[count]) count++;
    for (s = 0; s < SW_COUNT; s++) {
        const char *value = switch_restart_change(s);
        if (value && *value) bytes += strlen(switch_name(s)) + strlen(value) + 2;
    }
    /* One allocation for the vector and new strings. execve only reads
     * the unchanged strings, which stay in the original environment. */
    entries = malloc((count + SW_COUNT + 1) * sizeof *entries + bytes);
    if (!entries) return NULL;
    p = (char *)(entries + count + SW_COUNT + 1);
    for (i = 0; i < count; i++) entries[i] = environ[i];
    for (s = 0; s < SW_COUNT; s++) {
        const char *value = switch_restart_change(s);
        const char *name = switch_name(s);
        size_t n = strlen(name);
        if (!value) continue;
        for (i = j = 0; i < count; i++)
            if (strncmp(entries[i], name, n) || entries[i][n] != '=')
                entries[j++] = entries[i];
        count = j;
        if (*value) {
            size_t len = strlen(value) + 1;
            entries[count++] = p;
            memcpy(p, name, n);
            p[n] = '=';
            memcpy(p + n + 1, value, len);
            p += n + 1 + len;
        }
    }
    entries[count] = NULL;
    return entries;
}
#endif

void recomp_restart_self(void)
{
#if defined(_WIN32)
    wchar_t *env;
#else
    char **env;
#endif
    if (!restart_argv || !restart_argv[0]) {
        switches_restart_cancel();
        return;
    }
    /* A recording or a play ends here, as the new run doesn't run this one's
     * exit (port/playback.c). */
    { extern void playback_restart(void); playback_restart(); }
    { extern void developer_restart(void); developer_restart(); }
    env = restart_environment();
    switches_restart_cancel();
    if (!env) {
        recomp_log_i(RL_ERROR, WIN, " could not prepare the restart environment\n");
        return;
    }
    fflush(stdout);
    /* What the rings hold, written before the next run starts on the same
     * log; if it can't start, this run's lines go on, each at once. */
    mcpx_apu_stop_output();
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
                              CREATE_UNICODE_ENVIRONMENT | (n > 0 ? EXTENDED_STARTUPINFO_PRESENT : 0),
                              env, NULL,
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
    execve(restart_argv[0], restart_argv, env);  /* only returns on failure */
    recomp_log_i(RL_ERROR, WIN, " could not relaunch: %s\n", strerror(errno));
#endif
    mcpx_apu_restore_output();
    free(env);
}
