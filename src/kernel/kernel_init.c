/*
 * kernel_init.c - The kernel layer's start and end, and its log
 *
 * This file provides:
 *   - xbox_kernel_init() - makes the log, before any game code runs
 *   - xbox_kernel_shutdown() - says the layer is going
 *   - xbox_log() - the log itself (xbox_kernel.log, or stderr), written
 *     as the engine's other log is, by the log's own thread
 *     (src/platform/recomp_log.h): a line is a piece of its own, so no
 *     lock keeps threads' lines apart, and no thread waits for the file
 *
 * The game's kernel imports are kernel_bridge.c's: xbox_kernel_bridge_init()
 * routes each slot of the game's thunk table to its bridge_* function.
 */

#include "kernel.h"
#include "platform/recomp_log.h"
#include "platform/switches.h"
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <time.h>

/* ============================================================================
 * Logging Implementation
 * ============================================================================ */

static int   g_log_file = -1;        /* recomp_log_file's number, or -1: stderr */
static int   g_log_level = XBOX_LOG_INFO;

static const char* xbox_log_level_str(int level)
{
    switch (level) {
        case XBOX_LOG_ERROR: return "ERROR";
        case XBOX_LOG_WARN:  return "WARN ";
        case XBOX_LOG_INFO:  return "INFO ";
        case XBOX_LOG_DEBUG: return "DEBUG";
        case XBOX_LOG_TRACE: return "TRACE";
        default:             return "?????";
    }
}

void xbox_log(int level, const char* subsystem, const char* fmt, ...)
{
    va_list args, again;
    char timestamp[32], stack[1024], *text = stack;
    SYSTEMTIME st;
    int n;

    if (level > g_log_level)
        return;

    GetLocalTime(&st);
    snprintf(timestamp, sizeof(timestamp), "%02d:%02d:%02d.%03d",
        st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);

    /* The message, then the whole line as one piece. */
    va_start(args, fmt);
    va_copy(again, args);
    n = vsnprintf(stack, sizeof stack, fmt, args);
    if (n >= (int)sizeof stack) {
        char *heap = (char *)malloc((size_t)n + 1);
        if (heap) {
            vsnprintf(heap, (size_t)n + 1, fmt, again);
            text = heap;
        }
    }
    va_end(again);
    va_end(args);

    if (g_log_file >= 0)
        recomp_log_to(g_log_file, "[%s] %s [%-6s] %s\n", timestamp, xbox_log_level_str(level), subsystem, text);
    else
        recomp_log("[%s] %s [%-6s] %s\n", timestamp, xbox_log_level_str(level), subsystem, text);
    if (text != stack)
        free(text);
}

/* ============================================================================
 * xbox_kernel_init - Initialize the kernel replacement layer
 *
 * Must be called before any game code runs. Opens the log (xbox_kernel.log,
 * at the level XBOX_LOG_LEVEL names) and says the layer is ready.
 * ============================================================================ */

void xbox_kernel_init(void)
{
    /* Make the log file, or fall back to stderr */
    g_log_file = recomp_log_file("xbox_kernel.log");

    /* Set log level from environment variable if present */
    const char* log_env = sw_text(SW_XBOX_LOG_LEVEL);
    if (log_env) {
        g_log_level = atoi(log_env);
        if (g_log_level < XBOX_LOG_ERROR) g_log_level = XBOX_LOG_ERROR;
        if (g_log_level > XBOX_LOG_TRACE) g_log_level = XBOX_LOG_TRACE;
    }

    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "=== Xbox Kernel Replacement Layer initializing ===");
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "Kernel version: %u.%u.%u.%u (emulated)",
        xbox_KrnlVersion.Major, xbox_KrnlVersion.Minor,
        xbox_KrnlVersion.Build, xbox_KrnlVersion.Qfe);

    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "=== Xbox Kernel Replacement Layer ready ===");
}

/* ============================================================================
 * xbox_kernel_shutdown - Clean up the kernel replacement layer
 * ============================================================================ */

void xbox_kernel_shutdown(void)
{
    /* The file stays the log's: the log's own thread may still have lines
     * for it, and writes them out at the process's end. */
    xbox_log(XBOX_LOG_INFO, XBOX_LOG_THUNK,
        "=== Xbox Kernel Replacement Layer shutting down ===");
}
