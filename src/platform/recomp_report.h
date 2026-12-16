#ifndef RECOMP_REPORT_H
#define RECOMP_REPORT_H

#include "log_tags.h"

/* A window belongs to the thread that already owns the counters. Only the
 * clock crosses threads. Uptime keeps the GPU and APU's early first sample,
 * fixed keeps the minute and logger deadlines anchored after a late tick. */
enum report_start { REPORT_DELAY, REPORT_UPTIME, REPORT_FIXED };
struct report_window {
    long long period, last, next;
    enum report_start start;
    int started;
};
#define REPORT_WINDOW(ms, policy) { (ms), 0, 0, (policy), 0 }
#define REPORT_SHORT_MS 5000
#define REPORT_NORMAL_MS 10000
#define REPORT_MINUTE_MS 60000

/* The logger publishes one tick per drain. Standalone consumers without
 * a logger retain their caller's clock (including the GPU's 32-bit clock). */
long long recomp_report_tick(void);
static inline long long recomp_report_at(long long fallback)
{
    long long tick = recomp_report_tick();
    return tick ? tick : fallback;
}
/* Only the GPU's fallback is a wrapping GetTickCount. Extend it relative
 * to the last sample. A backwards timestamp on other clocks is not due. */
static inline long long recomp_report_at32(const struct report_window *w, unsigned fallback)
{
    long long tick = recomp_report_tick();
    return tick ? tick : w->last + (fallback - (unsigned)w->last);
}
int recomp_report_due(struct report_window *w, long long tick);

struct report_counter {
    const char *name;
    unsigned long long value;
};

/* Register a snapshot, with the units in its names. Only the owner takes
 * the values, once. No pointers to its counters survive the call. */
#define RC(name, value) { #name, (unsigned long long)(value) }
#define RC_VALUES(...) (const struct report_counter[]){ __VA_ARGS__, { 0, 0 } }
#define RC_FIELDS(group, ...) #group, RC_VALUES(__VA_ARGS__)
#define RC_TAKE(counter) __atomic_exchange_n(&(counter), 0, __ATOMIC_RELAXED)
void recomp_report_write(const char *group, const struct report_counter *fields,
                         const char *tag, const char *fmt, ...) __attribute__((format(printf, 4, 5)));
#define recomp_report(fields, tag, ...) \
    recomp_report_write(fields, "", "[" RL_TAG_##tag "]" __VA_ARGS__)
#define recomp_report_i(fields, tag, ...) \
    recomp_report_write(fields, "", "  [" RL_TAG_##tag "]" __VA_ARGS__)

#define recomp_report_text(fields, tag, ...) \
    recomp_report_write(fields, ":" RL_TAG_##tag, __VA_ARGS__)

#endif
