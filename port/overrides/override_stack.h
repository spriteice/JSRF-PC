/* Guest stack operations for overrides. Included after the guest registers. */
#ifndef OVERRIDE_STACK_H
#define OVERRIDE_STACK_H

#include "override_table.h"

/* Use the table's address token as the key. A missing row fails to compile. */
#define OVERRIDE_POP(va, file, name, reason, pops) OVERRIDE_POP_##va = pops,
enum { OVERRIDE_TABLE(OVERRIDE_POP) };
#undef OVERRIDE_POP
#define OVERRIDE_BYTES(va) OVERRIDE_POP_0x##va##u

/* The body can return early, run the lifted body, or delegate to another
 * guest function. Only a frame still at its return address needs a pop.
 * Report unexpected movement without overwriting the guest's stack. */
static inline int override_return(uint32_t base, unsigned pops)
{
    if (!pops) return 1;  /* no guest ret (ExitThread) */
    if (g_esp == base) g_esp = base + pops;
    return g_esp == base + pops;
}

/* Put the epilogue outside the body so even a bare return goes through it.
 * The CRT stack probe relocates its return address by the incoming eax.
 * RECOMP_CHECK reports once per call site. Keep it in the public wrapper
 * so a bad return cannot silence another override in the same file. */
#define OVERRIDE(va) OVERRIDE_FRAME(va, 0u)
#define STACK_PROBE_OVERRIDE(va) OVERRIDE_FRAME(va, g_eax)
#define OVERRIDE_FRAME(va, frame)                                             \
    static inline void override_body_##va(void);                              \
    void sub_##va(void)                                                       \
    {                                                                         \
        const uint32_t base = g_esp - (frame);                                \
        const unsigned pops = OVERRIDE_BYTES(va);                             \
        override_body_##va();                                                 \
        const int returned = override_return(base, pops);                      \
        RECOMP_CHECK(returned, "sub_" #va " left esp at %08X, expected %08X", \
                     g_esp, base + pops);                                     \
    }                                                                         \
    static inline void override_body_##va(void)

/* Scratch storage and nested calls restore a saved position, never a
 * byte count. Text buffers start below the original font call's frame
 * even when the measurement has already returned. */
typedef struct { uint32_t saved; } GuestStack;

static inline GuestStack guest_scratch(uint32_t bytes)
{
    GuestStack stack = { g_esp };
    g_esp -= bytes;
    return stack;
}

static inline GuestStack guest_text_scratch(uint32_t entry, uint32_t length)
{
    GuestStack stack = { g_esp };
    g_esp = (entry - (length + 16u)) & ~15u;
    return stack;
}

static inline void guest_stack_restore(GuestStack stack)
{
    g_esp = stack.saved;
}

static inline void guest_push(uint32_t word)
{
    g_esp -= 4;
    GARG(0) = word;
}

#endif /* OVERRIDE_STACK_H */
