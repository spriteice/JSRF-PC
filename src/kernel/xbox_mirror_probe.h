/* Optional MMTRACE first-use probe for the ordinary RAM mirrors. Keep
 * each view mapped at its original address. Deferring access avoids an
 * unmap/remap race and allocation or logging inside the fault handler. */
#pragma once
#include "xbox_memory_layout.h"
#ifndef _WIN32
#include <errno.h>
#include <sys/mman.h>
#endif

typedef struct {
    uintptr_t base, pc;
    size_t size;
    uint32_t state, first;
    int write;
} XboxMirrorProbe;

enum { MIRROR_DISABLED, MIRROR_PENDING, MIRROR_OPENING, MIRROR_OPEN };
extern XboxMirrorProbe xbox_mirrors[XBOX_NUM_MIRRORS];

/* Before workers start. The tiled aperture is never probed. */
static inline int xbox_mirror_arm(XboxMirrorProbe *p, void *base, size_t size)
{
    DWORD old;
    if (!base || !size || !VirtualProtect(base, size, PAGE_NOACCESS, &old)) return 0;
    p->base = (uintptr_t)base;
    p->size = size;
    __atomic_store_n(&p->state, MIRROR_PENDING, __ATOMIC_RELEASE);
    return 1;
}

static inline int xbox_mirror_touch(uintptr_t addr, int write, uintptr_t pc)
{
    for (int i = 0; i < XBOX_NUM_MIRRORS; i++) {
        XboxMirrorProbe *p = &xbox_mirrors[i];
        uint32_t state = __atomic_load_n(&p->state, __ATOMIC_ACQUIRE);
        if (!state || addr - p->base >= p->size) continue;
        if (state == MIRROR_PENDING &&
            __atomic_compare_exchange_n(&p->state, &state, MIRROR_OPENING, 0,
                                        __ATOMIC_ACQ_REL, __ATOMIC_ACQUIRE)) {
            p->first = (uint32_t)(addr - p->base);
            p->write = write;
            p->pc = pc;
#ifdef _WIN32
            DWORD old, saved = GetLastError();
            int ok = VirtualProtect((void *)p->base, p->size, PAGE_READWRITE, &old);
            SetLastError(saved);
#else
            int saved = errno;
            int ok = mprotect((void *)p->base, p->size, PROT_READ | PROT_WRITE) == 0;
            errno = saved;
#endif
            __atomic_store_n(&p->state, ok ? MIRROR_OPEN : MIRROR_DISABLED, __ATOMIC_RELEASE);
            return ok;
        }
        /* Two threads can fault before either resumes. */
        while (state == MIRROR_OPENING)
            state = __atomic_load_n(&p->state, __ATOMIC_ACQUIRE);
        return state == MIRROR_OPEN;
    }
    return 0;
}

/* OS file I/O does not deliver a userspace access violation. Mark the
 * requested range conservatively, even on a short or failed transfer. */
static inline void xbox_mirror_io(uintptr_t addr, size_t bytes, int write)
{
    if (!bytes) return;
    for (int i = 0; i < XBOX_NUM_MIRRORS; i++) {
        XboxMirrorProbe *p = &xbox_mirrors[i];
        uint32_t state = __atomic_load_n(&p->state, __ATOMIC_ACQUIRE);
        if (state == MIRROR_DISABLED || state == MIRROR_OPEN) continue;
        if (addr - p->base < p->size)
            xbox_mirror_touch(addr, write, 0);
        else if (p->base - addr < bytes)
            xbox_mirror_touch(p->base, write, 0);
    }
}
