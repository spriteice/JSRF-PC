/*
 * recomp_log.c - the log: one call for each piece of it (recomp_log.h).
 */
#include "recomp_log.h"

#include <stdio.h>

void recomp_logv(const char *fmt, va_list ap)
{
    vfprintf(stderr, fmt, ap);
}

void recomp_log(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    recomp_logv(fmt, ap);
    va_end(ap);
}
