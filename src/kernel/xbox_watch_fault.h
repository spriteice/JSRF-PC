/* First chance at a write fault, ahead of heap guard and crash reporting. */
#pragma once
#include "xbox_watch.h"

#ifdef _WIN32
#include <windows.h>
static LONG WINAPI xbox_watch_exception(EXCEPTION_POINTERS *ep)
{
    const EXCEPTION_RECORD *er = ep->ExceptionRecord;
    if (er->ExceptionCode == EXCEPTION_ACCESS_VIOLATION && er->NumberParameters >= 2 &&
        er->ExceptionInformation[0] == 1 && xbox_mem_watch_fault(er->ExceptionInformation[1]))
        return EXCEPTION_CONTINUE_EXECUTION;
    return EXCEPTION_CONTINUE_SEARCH;
}
#else
#include <signal.h>
#include <ucontext.h>
static inline int xbox_watch_signal(int sig, siginfo_t *si, void *ctx)
{
#if defined(__linux__) && defined(__x86_64__)
    return sig == SIGSEGV && si->si_code == SEGV_ACCERR && ctx &&
           (((ucontext_t *)ctx)->uc_mcontext.gregs[REG_ERR] & 2) &&
           xbox_mem_watch_fault((uintptr_t)si->si_addr);
#else
    return 0;
#endif
}
#endif
