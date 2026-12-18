/* First chance at a write fault, ahead of heap guard and crash reporting. */
#pragma once
#include "xbox_watch.h"
#include "xbox_mirror_probe.h"

#ifdef _WIN32
#include <windows.h>
static LONG WINAPI xbox_watch_exception(EXCEPTION_POINTERS *ep)
{
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 &&
        er->ExceptionInformation[0] <= 1) {
        int write = (int)er->ExceptionInformation[0];
        uintptr_t addr = er->ExceptionInformation[1];
        if ((write && xbox_mem_watch_fault(addr)) ||
            xbox_mirror_touch(addr, write, (uintptr_t)er->ExceptionAddress))
            return EXCEPTION_CONTINUE_EXECUTION;
    }
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
#include <signal.h>
#include <ucontext.h>
static inline int xbox_watch_signal(int sig, siginfo_t *si, void *ctx)
{
#if defined(__linux__) && defined(__x86_64__)
    if (sig != SIGSEGV || si->si_code != SEGV_ACCERR || !ctx) return 0;
    const greg_t *regs = ((ucontext_t *)ctx)->uc_mcontext.gregs;
    if (regs[REG_ERR] & 16) return 0; /* instruction fetch */
    int write = (regs[REG_ERR] & 2) != 0;
    uintptr_t addr = (uintptr_t)si->si_addr;
    return (write && xbox_mem_watch_fault(addr)) ||
           xbox_mirror_touch(addr, write, (uintptr_t)regs[REG_RIP]);
#else
    return 0;
#endif
}
#endif
