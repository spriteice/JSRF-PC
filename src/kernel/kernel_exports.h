/* Ordinals and scheduling policy shared by dispatch and the guest lock.
 * These lookups need no bridge symbols, even in a scheduler-only build. */
#ifndef XBOX_KERNEL_EXPORTS_H
#define XBOX_KERNEL_EXPORTS_H

enum {
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout) KORD_##name = ord,
#define KERNEL_DATA(ord, name, slot) KORD_##name = ord,
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
};

enum {
    K_BLOCK      = 1,   /* give up the guest lock around the whole bridge */
    K_LOG_WAIT   = 2,   /* time the call in the wait log */
    K_LOG_SIGNAL = 4,   /* record the call as a signal */
    K_LEAF       = 8,   /* look past the caller's leaf helper */
    K_STALL_ONLY = 16,  /* bridge manages the lock, still counts as waiting */
    K_SPIN       = 32   /* lock churn, excluded from the stall duration */
};

static inline unsigned kernel_call_flags(unsigned ordinal)
{
    switch (ordinal) {
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout) case ord: return flags;
#define KERNEL_DATA(ord, name, slot)
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
    default: return 0;
    }
}

static inline int kernel_timeout_arg(unsigned ordinal)
{
    switch (ordinal) {
#define KERNEL_FUNCTION(ord, name, cc, bytes, route, flags, timeout) case ord: return timeout;
#define KERNEL_DATA(ord, name, slot)
#include "../../tools/xbe_parser/kernel_exports.inc"
#undef KERNEL_DATA
#undef KERNEL_FUNCTION
    default: return -1;
    }
}

#endif
