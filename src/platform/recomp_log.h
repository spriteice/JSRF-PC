/*
 * recomp_log.h - the log: one call for each piece of it.
 *
 * Everything the engine writes to its log, what the launchers keep as
 * last-run.log, goes through one call:
 *
 *     recomp_log("[LOAD] mission %08X stage %08X\n", mission, stage);
 *
 * as fprintf(stderr, ...) wrote it: the same text, a piece of a line or a
 * whole one, each call one piece. It writes to stderr at once.
 */
#ifndef RECOMP_LOG_H
#define RECOMP_LOG_H

#include <stdarg.h>

#ifdef __cplusplus
extern "C" {
#endif

/* A piece of the log, formatted as printf formats it. */
void recomp_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void recomp_logv(const char *fmt, va_list ap) __attribute__((format(printf, 1, 0)));

#ifdef __cplusplus
}
#endif

#endif /* RECOMP_LOG_H */
