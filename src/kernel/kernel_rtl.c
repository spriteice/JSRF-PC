/*
 * kernel_rtl.c - Xbox Runtime Library Functions
 *
 * Implements Rtl* functions: critical sections, string init/conversion,
 * NTSTATUS→Win32 error mapping, time conversion, sprintf variants.
 *
 * Most of these map 1:1 to Win32 CRT functions.
 *
 * The exports' bridges are here too, each beside the function it calls:
 * kernel_bridge.c routes the game's kernel calls to them, and
 * kernel_bridge.h declares them under this file.
 */

#include "kernel.h"
#include "platform/switches.h"
/* RECOMP_TLS, and the guest stack pointer the contention report walks. */
#include "xbox_memory_layout.h"
#include "guest_callers.h"
#include <stdio.h>
#include <stdlib.h>
#include <stddef.h>
#include <stdarg.h>
#include <string.h>
#include <ctype.h>
#include "platform/recomp_log.h"
#include <float.h>
#include "kernel_bridge.h"

/* ============================================================================
 * String Conversion (ANSI ↔ Unicode)
 * ============================================================================ */

NTSTATUS __stdcall xbox_RtlAnsiStringToUnicodeString(
    PXBOX_UNICODE_STRING DestinationString,
    PXBOX_ANSI_STRING SourceString,
    BOOLEAN AllocateDestinationString)
{
    ULONG unicode_len;

    if (!DestinationString || !SourceString)
        return STATUS_INVALID_PARAMETER;

    unicode_len = (SourceString->Length + 1) * sizeof(WCHAR);

    if (AllocateDestinationString) {
        DestinationString->Buffer = (PWCHAR)HeapAlloc(GetProcessHeap(), HEAP_ZERO_MEMORY, unicode_len);
        if (!DestinationString->Buffer)
            return STATUS_NO_MEMORY;
        DestinationString->MaximumLength = (USHORT)unicode_len;
    } else if (DestinationString->MaximumLength < unicode_len) {
        return STATUS_BUFFER_OVERFLOW;
    }

    int result = MultiByteToWideChar(CP_ACP, 0,
        SourceString->Buffer, SourceString->Length,
        DestinationString->Buffer, DestinationString->MaximumLength / sizeof(WCHAR));

    if (result > 0) {
        DestinationString->Length = (USHORT)(result * sizeof(WCHAR));
        DestinationString->Buffer[result] = L'\0';
        return STATUS_SUCCESS;
    }

    return STATUS_UNSUCCESSFUL;
}

/* ============================================================================
 * String Comparison
 * ============================================================================ */

BOOLEAN __stdcall xbox_RtlEqualString(
    PXBOX_ANSI_STRING String1,
    PXBOX_ANSI_STRING String2,
    BOOLEAN CaseInSensitive)
{
    USHORT i;

    if (String1->Length != String2->Length)
        return FALSE;

    /* A counted string: all Length bytes count, a 0 among them too, and none
     * need follow them. The C library's string compares stop at a 0. */
    if (!CaseInSensitive)
        return memcmp(String1->Buffer, String2->Buffer, String1->Length) == 0;
    for (i = 0; i < String1->Length; i++)
        if (toupper((unsigned char)String1->Buffer[i]) != toupper((unsigned char)String2->Buffer[i]))
            return FALSE;
    return TRUE;
}

/* ============================================================================
 * Critical Sections (direct 1:1 mapping)
 * ============================================================================ */

/*
 * Critical sections, shadowed onto real host locks.
 *
 * These used to be no-ops, on the stated grounds that every Xbox thread ran
 * synchronously so there was no contention. That stopped being true when
 * PsCreateSystemThreadEx began spawning real threads: a title's worker and its
 * main thread now run at the same time on different host threads, and the
 * locks the title takes to keep them apart did nothing.
 *
 * The failure that produced is worth describing, because it looks like
 * anything but a lock. Half-Life 2's level load faulted intermittently -- four
 * runs, three different functions, one clean -- and any attempt to observe it
 * made it disappear, including two plain stores to globals. Registers held
 * fragments of strings where pointers belonged, which is what a half-updated
 * structure looks like from the other thread.
 *
 * The Xbox RTL_CRITICAL_SECTION is 20 bytes of 32-bit layout and a Win32
 * CRITICAL_SECTION is 40 bytes of 64-bit layout, so the guest's own structure
 * cannot back a host lock. Shadow it instead: the guest pointer is the key,
 * the host lock lives here, and the guest's bytes are left alone. Win32
 * critical sections are recursive, which matches RTL semantics.
 *
 * Lazily created on first use rather than in RtlInitializeCriticalSection,
 * because a title can perfectly well use a statically zeroed one it never
 * announced.
 */
#define XBOX_CS_TABLE_SIZE 4096

typedef struct {
    uintptr_t        key;        /* guest critical section; 0 means free */
    CRITICAL_SECTION cs;
    /* Who holds it, and the guest call site that took it.
     *
     * A deadlock report can already say which lock and which thread. What it
     * cannot say is where the holder took it, and that is the only part that
     * points at code. Written after the lock is held and cleared as the last
     * recursion is released, so a waiter reads a consistent pair or a stale
     * one -- never a torn address. Nothing depends on them being current;
     * they exist to be printed. */
    volatile uint32_t      owner_site;
    volatile unsigned long owner_tid;
    volatile long          depth;
} XBOX_CS_SLOT;

static XBOX_CS_SLOT g_cs_table[XBOX_CS_TABLE_SIZE];

/* The slot a shadow lock lives in, or NULL if it is not one of ours --
 * RECOMP_CS_MODE=single hands out a lock that belongs to no slot. */
static XBOX_CS_SLOT* xbox_cs_slot_of(CRITICAL_SECTION* cs)
{
    char* p = (char*)cs;
    if (p < (char*)&g_cs_table[0]
            || p >= (char*)&g_cs_table[XBOX_CS_TABLE_SIZE])
        return NULL;
    return (XBOX_CS_SLOT*)(p - offsetof(XBOX_CS_SLOT, cs));
}
static SRWLOCK      g_cs_table_lock = SRWLOCK_INIT;
static int          g_cs_table_full;

/* RECOMP_CS_MODE=single puts every guest critical section behind one recursive
 * lock.
 *
 * Deadlock-free by construction -- there is only one lock, so there is no order
 * to invert -- and deliberately NOT the default. A title that deadlocks under
 * real locks is telling you its threads are reaching a place the console's
 * would not, and collapsing the hierarchy hides that rather than answering it.
 * What it is good for is deciding whether a lock cycle is the last thing in the
 * way: if the title still does not get further with this on, the cycle was not
 * what was stopping it.
 *
 * Safe only because guest code here never holds a lock while waiting on another
 * guest thread to make progress -- the runtime's own I/O completes
 * synchronously. That would not hold in general.
 */
static CRITICAL_SECTION g_cs_single;
static INIT_ONCE g_cs_single_once = INIT_ONCE_STATIC_INIT;
static int g_cs_single_said;

static BOOL CALLBACK xbox_cs_single_init(PINIT_ONCE o, PVOID p, PVOID *c)
{
    (void)o; (void)p; (void)c;
    InitializeCriticalSection(&g_cs_single);
    return TRUE;
}

static CRITICAL_SECTION* xbox_cs_shadow(PRTL_CRITICAL_SECTION guest)
{
    const char* mode = sw_text(SW_RECOMP_CS_MODE);
    if (mode && !strcmp(mode, "single")) {
        if (!__atomic_exchange_n(&g_cs_single_said, 1, __ATOMIC_RELAXED))
            recomp_log_i(RL_INFO, CS, " RECOMP_CS_MODE=single: every guest lock "
                            "shares one recursive lock\n");
        if (!guest)
            return NULL;
        InitOnceExecuteOnce(&g_cs_single_once, xbox_cs_single_init, NULL, NULL);
        return &g_cs_single;
    }
    uintptr_t key = (uintptr_t)guest;
    CRITICAL_SECTION* found = NULL;
    size_t home, i;

    if (!key)
        return NULL;
    home = (size_t)((key >> 4) % XBOX_CS_TABLE_SIZE);

    /* Shared pass first: after start-up almost every call finds an existing
     * entry, and taking the table exclusively for each of those would put a
     * global serialisation point in front of the title's own locks. */
    AcquireSRWLockShared(&g_cs_table_lock);
    for (i = 0; i < XBOX_CS_TABLE_SIZE; i++) {
        XBOX_CS_SLOT* slot = &g_cs_table[(home + i) % XBOX_CS_TABLE_SIZE];
        if (slot->key == key) { found = &slot->cs; break; }
        if (slot->key == 0) break;
    }
    ReleaseSRWLockShared(&g_cs_table_lock);
    if (found)
        return found;

    AcquireSRWLockExclusive(&g_cs_table_lock);
    for (i = 0; i < XBOX_CS_TABLE_SIZE; i++) {
        XBOX_CS_SLOT* slot = &g_cs_table[(home + i) % XBOX_CS_TABLE_SIZE];
        if (slot->key == key) { found = &slot->cs; break; }
        if (slot->key == 0) {
            InitializeCriticalSection(&slot->cs);
            slot->key = key;             /* published last: a shared reader
                                          * that sees the key sees a live
                                          * lock behind it */
            found = &slot->cs;
            break;
        }
    }
    ReleaseSRWLockExclusive(&g_cs_table_lock);

    if (!found && !g_cs_table_full) {
        g_cs_table_full = 1;
        xbox_log(XBOX_LOG_ERROR, XBOX_LOG_RTL,
                 "critical-section table full at %d entries; further locks "
                 "are unprotected", XBOX_CS_TABLE_SIZE);
    }
    return found;
}

/* Contention is worth saying out loud.
 *
 * Now that these locks are real, a title that leaks one -- or a thread of ours
 * that holds one somewhere the console's would not -- deadlocks instead of
 * sailing through. That looks like a hang with no output at all, so the first
 * time a lock is actually contended, say which one and who is waiting.
 * TryEnter first, so the common uncontended path costs nothing extra.
 */
/* The guest VA is what cross-references against a disassembly; the native
 * pointer does not. */
extern ptrdiff_t g_xbox_mem_offset;

extern RECOMP_TLS uint32_t g_esp;

/* A guest backtrace, printed where the guest is standing.
 *
 * This runs on the guest thread -- g_esp is thread-local and therefore real
 * here, which it is not in the watchdog or any sampling thread. The callers
 * are guest_callers.c's scan of the stack, approximate by construction: a
 * stale return address from an earlier call can look like a frame. It is
 * still the difference between knowing two threads are deadlocked and
 * knowing which two paths did it. */
static void xbox_guest_backtrace(int depth)
{
    uint32_t caller[16];
    int n = xbox_guest_callers(g_esp, 0, 256, caller, NULL, depth < 16 ? depth : 16), i;

    for (i = 0; i < n; i++)
        recomp_log_i(RL_INFO, CS, "     guest 0x%08X\n", caller[i]);
}

static LONG g_cs_contention_reports;
static LONG g_cs_enters, g_cs_leaves;

/* Which CRT lock is this?
 *
 * MSVC keeps its internal locks in a table of {CRITICAL_SECTION*, refcount}
 * pairs, so a contended address can be named by its index rather than left as
 * a bare pointer. The index is what the CRT's own headers document: 1 is the
 * stdio scan lock, 4 the heap, and 16 upwards are the per-stream locks. The
 * table's address is per-title, so it is supplied rather than assumed.
 */
static uint32_t g_crt_lock_table, g_crt_lock_count;

void xbox_SetCrtLockTable(uint32_t table_va, uint32_t count)
{
    g_crt_lock_table = table_va;
    g_crt_lock_count = count;
}

static int xbox_crt_lock_index(uint32_t guest_va)
{
    uint32_t i;

    if (!g_crt_lock_table)
        return -1;
    for (i = 0; i < g_crt_lock_count; i++) {
        uint32_t slot = *(const uint32_t *)((uintptr_t)(g_crt_lock_table + i * 8)
                                            + g_xbox_mem_offset);
        if (slot == guest_va)
            return (int)i;
    }
    return -1;
}

/* Every acquisition and release of a lock the CRT names, in order.
 *
 * A deadlock report says which two locks are crossed but not how they got that
 * way, and the two candidate explanations need opposite fixes: the title really
 * does take them in two orders (its problem, and it shipped, so unlikely), or
 * this runtime dropped a release somewhere and a lock that should be free is
 * still held (our problem). The order in this log tells them apart.
 *
 * Gated on RECOMP_CS_TRACE_CRT because it is one table scan per lock operation
 * and the CRT locks are hot. */
static void crt_lock_trace(const char *what, PRTL_CRITICAL_SECTION guest)
{
    const char *v = sw_text(SW_RECOMP_CS_TRACE_CRT);
    int idx, all;
    uint32_t va;

    if (!v)
        return;
    all = !strcmp(v, "all");
    va = (uint32_t)((uintptr_t)guest - (uintptr_t)g_xbox_mem_offset);
    idx = xbox_crt_lock_index(va);
    /* "all" logs by address as well as index. Whether a lock's release is
     * missing or merely unrecognised by the index lookup are different bugs,
     * and only the raw address separates them. */
    /* One lock, both sides, with the guest stack that got there.
     *
     * A take at one address and a release 0x78 lower is not a lock protocol
     * this runtime can reason about from addresses alone -- it needs the two
     * call sites, because the question is whether the guest computed different
     * addresses or we did. */
    {
        const char *w = sw_text(SW_RECOMP_CS_WATCH);
        if (w && va == (uint32_t)strtoul(w, NULL, 0)) {
            recomp_log_i(RL_INFO, CSWATCH, " t%-6lu %s 0x%08X\n",
                    (unsigned long)GetCurrentThreadId(), what, va);
            xbox_guest_backtrace(8);
        }
    }

    if (all) {
        recomp_log_i(RL_INFO, CSTRACE, " t%-6lu %-4s 0x%08X idx %d\n",
                (unsigned long)GetCurrentThreadId(), what, va, idx);
        return;
    }
    if (idx < 0)
        return;
    recomp_log_i(RL_INFO, CSTRACE, " t%-6lu %-4s lock %d\n",
            (unsigned long)GetCurrentThreadId(), what, idx);
}

extern RECOMP_TLS uint32_t g_xbox_kernel_caller;

static void xbox_cs_note_owner(CRITICAL_SECTION* cs)
{
    XBOX_CS_SLOT* slot = xbox_cs_slot_of(cs);
    if (!slot)
        return;
    slot->owner_site = g_xbox_kernel_caller;
    slot->owner_tid  = GetCurrentThreadId();
    slot->depth++;
}

static void xbox_cs_clear_owner(CRITICAL_SECTION* cs)
{
    XBOX_CS_SLOT* slot = xbox_cs_slot_of(cs);
    if (!slot)
        return;
    if (--slot->depth <= 0) {
        slot->depth = 0;
        slot->owner_tid = 0;
    }
}

VOID __stdcall xbox_RtlEnterCriticalSection(PRTL_CRITICAL_SECTION CriticalSection)
{
    CRITICAL_SECTION* cs = xbox_cs_shadow(CriticalSection);
    if (!cs)
        return;
    InterlockedIncrement(&g_cs_enters);
    crt_lock_trace("take", CriticalSection);
    if (TryEnterCriticalSection(cs)) {
        xbox_kernel_call_waited(0);
        xbox_cs_note_owner(cs);
        return;
    }
    xbox_kernel_call_waited(1);
    if (InterlockedIncrement(&g_cs_contention_reports) <= 16) {
        recomp_log_i(RL_INFO, CS, " thread %lu waiting on guest lock 0x%08X"
                        " (held by thread %lu)\n",
                (unsigned long)GetCurrentThreadId(),
                (uint32_t)((uintptr_t)CriticalSection
                           - (uintptr_t)g_xbox_mem_offset),
                (unsigned long)(uintptr_t)cs->OwningThread);
        {
            int idx = xbox_crt_lock_index(
                (uint32_t)((uintptr_t)CriticalSection
                           - (uintptr_t)g_xbox_mem_offset));
            if (idx >= 0)
                recomp_log_i(RL_INFO, CS, "   that is CRT lock %d\n", idx);
        }
        {
            /* Where the holder took it. The waiter's own backtrace below
             * says who is blocked; this is the half that says who to look
             * at. */
            XBOX_CS_SLOT* slot = xbox_cs_slot_of(cs);
            if (slot && slot->owner_tid)
                recomp_log_i(RL_INFO, CS, "   holder thread %lu took it at guest"
                                " 0x%08X (depth %ld)\n",
                        slot->owner_tid, slot->owner_site, slot->depth);
        }
        recomp_log_i(RL_INFO, CS, " enters=%ld leaves=%ld (outstanding %ld)\n",
                (long)g_cs_enters, (long)g_cs_leaves,
                (long)(g_cs_enters - g_cs_leaves));
        xbox_guest_backtrace(10);
    }
    EnterCriticalSection(cs);
    xbox_cs_note_owner(cs);
    if (g_cs_contention_reports <= 16) {
        recomp_log_i(RL_INFO, CS, " thread %lu acquired 0x%08X\n",
                (unsigned long)GetCurrentThreadId(),
                (uint32_t)((uintptr_t)CriticalSection
                           - (uintptr_t)g_xbox_mem_offset));
    }
}

VOID __stdcall xbox_RtlLeaveCriticalSection(PRTL_CRITICAL_SECTION CriticalSection)
{
    CRITICAL_SECTION* cs = xbox_cs_shadow(CriticalSection);
    if (cs) {
        InterlockedIncrement(&g_cs_leaves);
        crt_lock_trace("drop", CriticalSection);
        xbox_cs_clear_owner(cs);
        LeaveCriticalSection(cs);
    }
}

VOID __stdcall xbox_RtlInitializeCriticalSection(PRTL_CRITICAL_SECTION CriticalSection)
{
    /* Creating the shadow here is not required -- Enter does it -- but doing
     * it now keeps the first Enter off the exclusive path. */
    (void)xbox_cs_shadow(CriticalSection);
}

/* ============================================================================
 * Time Conversion
 * ============================================================================ */

BOOLEAN __stdcall xbox_RtlTimeFieldsToTime(PXBOX_TIME_FIELDS TimeFields, PLARGE_INTEGER Time)
{
    SYSTEMTIME st;
    FILETIME ft;

    st.wYear         = (WORD)TimeFields->Year;
    st.wMonth        = (WORD)TimeFields->Month;
    st.wDayOfWeek    = (WORD)TimeFields->Weekday;
    st.wDay          = (WORD)TimeFields->Day;
    st.wHour         = (WORD)TimeFields->Hour;
    st.wMinute       = (WORD)TimeFields->Minute;
    st.wSecond       = (WORD)TimeFields->Second;
    st.wMilliseconds = (WORD)TimeFields->Milliseconds;

    if (!SystemTimeToFileTime(&st, &ft))
        return FALSE;

    Time->LowPart  = ft.dwLowDateTime;
    Time->HighPart = ft.dwHighDateTime;
    return TRUE;
}

VOID __stdcall xbox_RtlTimeToTimeFields(PLARGE_INTEGER Time, PXBOX_TIME_FIELDS TimeFields)
{
    FILETIME ft;
    SYSTEMTIME st;

    ft.dwLowDateTime  = Time->LowPart;
    ft.dwHighDateTime = Time->HighPart;

    if (FileTimeToSystemTime(&ft, &st)) {
        TimeFields->Year         = (SHORT)st.wYear;
        TimeFields->Month        = (SHORT)st.wMonth;
        TimeFields->Day          = (SHORT)st.wDay;
        TimeFields->Hour         = (SHORT)st.wHour;
        TimeFields->Minute       = (SHORT)st.wMinute;
        TimeFields->Second       = (SHORT)st.wSecond;
        TimeFields->Milliseconds = (SHORT)st.wMilliseconds;
        TimeFields->Weekday      = (SHORT)st.wDayOfWeek;
    } else {
        memset(TimeFields, 0, sizeof(XBOX_TIME_FIELDS));
    }
}

/* ============================================================================
 * Exception Handling
 * ============================================================================ */

VOID __stdcall xbox_RtlRip(PCHAR ApiName, PCHAR Expression, PCHAR Message)
{
    xbox_log(XBOX_LOG_ERROR, XBOX_LOG_RTL, "RtlRip: %s - %s: %s",
        ApiName ? ApiName : "?",
        Expression ? Expression : "?",
        Message ? Message : "?");

#ifdef _DEBUG
    DebugBreak();
#endif
}

/* ── RtlCompareMemory (268) / RtlCompareMemoryUlong (269) ──
 *
 * Both answer "how far do these match", counted in bytes from the start, and
 * both are used to decide whether a buffer needs work rather than to do it.
 * Unbridged they returned 0, which reads as "differs at the first byte" -- the
 * safe-looking answer that is wrong whenever the caller is checking for a
 * region it can skip.
 *
 * RtlCompareMemoryUlong compares against a repeating ULONG and only ever
 * examines whole ULONGs, so a length that is not a multiple of four leaves the
 * remainder uncompared; the count it returns is still in bytes.
 */
void bridge_RtlCompareMemory(void)
{
    uint32_t a_va   = STACK_ARG(0);
    uint32_t b_va   = STACK_ARG(1);
    uint32_t length = STACK_ARG(2);
    const uint8_t *a, *b;
    uint32_t i;

    if (!a_va || !b_va || !length) {
        g_eax = 0;
        return;
    }
    a = (const uint8_t *)XBOX_TO_NATIVE(a_va);
    b = (const uint8_t *)XBOX_TO_NATIVE(b_va);
    for (i = 0; i < length; i++) {
        if (a[i] != b[i])
            break;
    }
    g_eax = i;
}

void bridge_RtlCompareMemoryUlong(void)
{
    uint32_t base_va = STACK_ARG(0);
    uint32_t length  = STACK_ARG(1);
    uint32_t pattern = STACK_ARG(2);
    uint32_t i;

    if (!base_va) {
        g_eax = 0;
        return;
    }
    length &= ~3u;                      /* whole ULONGs only */
    for (i = 0; i < length; i += 4) {
        if (BRIDGE_MEM32(base_va + i) != pattern)
            break;
    }
    g_eax = i;
}

/* ── RtlNtStatusToDosError (ordinal 301) ─────────────────
 * ULONG RtlNtStatusToDosError(NTSTATUS Status)
 *
 * Converts an NTSTATUS to a Win32 error code.
 */
void bridge_RtlNtStatusToDosError(void)
{
    uint32_t status = STACK_ARG(0);

    /* Simple mapping of common status codes */
    switch (status) {
    case 0x00000000: g_eax = 0; break;          /* STATUS_SUCCESS → ERROR_SUCCESS */
    case 0xC0000034: g_eax = 2; break;          /* STATUS_OBJECT_NAME_NOT_FOUND → ERROR_FILE_NOT_FOUND */
    case 0xC000003A: g_eax = 3; break;          /* STATUS_OBJECT_PATH_NOT_FOUND → ERROR_PATH_NOT_FOUND */
    case 0xC0000022: g_eax = 5; break;          /* STATUS_ACCESS_DENIED → ERROR_ACCESS_DENIED */
    case 0xC0000008: g_eax = 6; break;          /* STATUS_INVALID_HANDLE → ERROR_INVALID_HANDLE */
    case 0xC0000017: g_eax = 8; break;          /* STATUS_NO_MEMORY → ERROR_NOT_ENOUGH_MEMORY */
    case 0xC000000D: g_eax = 87; break;         /* STATUS_INVALID_PARAMETER → ERROR_INVALID_PARAMETER */
    default:         g_eax = 317; break;         /* ERROR_MR_MID_NOT_FOUND (generic) */
    }
}

/* ── RtlInitAnsiString (ordinal 289) ──────────────────────
 * VOID RtlInitAnsiString(PANSI_STRING Destination, PCSZ Source)
 *
 * Fills an ANSI_STRING { USHORT Length; USHORT MaximumLength; PCHAR Buffer; }.
 * Unbridged this returned 0 and wrote nothing, so every path a title built
 * this way arrived at NtCreateFile as a null Buffer and failed with
 * STATUS_OBJECT_PATH_NOT_FOUND -- which looks like a missing file rather than
 * a missing bridge. Halo builds its map paths exactly this way.
 */
/* -- RtlEqualString (ordinal 279, 3 args) ----------------
 * BOOLEAN RtlEqualString(PSTRING String1, PSTRING String2, BOOLEAN CaseInSens)
 *
 * The fields are read out by hand rather than casting the guest struct. A
 * guest ANSI_STRING is {USHORT Length, USHORT MaximumLength, 32-bit Buffer},
 * eight bytes; the native one has a 64-bit PCHAR, so a cast would read
 * MaximumLength and Buffer from the wrong offsets and then dereference a guest
 * VA as a host address. RtlInitAnsiString stores a guest VA in that field --
 * see the bridge below -- so it has to be translated, not passed through.
 *
 * Stubbed, this returned 0: "never equal". Wreckless initialises a string and
 * compares it in a critical-section-protected lookup, so every comparison
 * missing turned that lookup into unbounded recursion and the process died of
 * a host stack overflow 200 kernel calls in.
 */
void bridge_RtlEqualString(void)
{
    uint32_t s1_va  = STACK_ARG(0);
    uint32_t s2_va  = STACK_ARG(1);
    uint32_t nocase = STACK_ARG(2);
    XBOX_ANSI_STRING a, b;

    if (!s1_va || !s2_va) {
        g_eax = 0;
        return;
    }
    a.Length        = BRIDGE_FIELD16(s1_va, XBOX_ANSI_STRING32, Length);
    a.MaximumLength = BRIDGE_FIELD16(s1_va, XBOX_ANSI_STRING32, MaximumLength);
    a.Buffer        = (PCHAR)XBOX_TO_NATIVE(BRIDGE_FIELD32(s1_va, XBOX_ANSI_STRING32, Buffer));
    b.Length        = BRIDGE_FIELD16(s2_va, XBOX_ANSI_STRING32, Length);
    b.MaximumLength = BRIDGE_FIELD16(s2_va, XBOX_ANSI_STRING32, MaximumLength);
    b.Buffer        = (PCHAR)XBOX_TO_NATIVE(BRIDGE_FIELD32(s2_va, XBOX_ANSI_STRING32, Buffer));

    if (!a.Buffer || !b.Buffer) {
        g_eax = 0;
        return;
    }
    g_eax = xbox_RtlEqualString(&a, &b, (BOOLEAN)nocase) ? 1 : 0;
}

void bridge_RtlInitAnsiString(void)
{
    uint32_t dest_va = STACK_ARG(0);
    uint32_t src_va  = STACK_ARG(1);

    if (!dest_va) {
        g_eax = 0;
        return;
    }
    if (src_va) {
        const char *src = (const char *)XBOX_TO_NATIVE(src_va);
        size_t len = strlen(src);
        if (len > 0xFFFE) {
            len = 0xFFFE;
        }
        BRIDGE_FIELD16(dest_va, XBOX_ANSI_STRING32, Length) = (uint16_t)len;
        BRIDGE_FIELD16(dest_va, XBOX_ANSI_STRING32, MaximumLength) = (uint16_t)(len + 1);
        BRIDGE_FIELD32(dest_va, XBOX_ANSI_STRING32, Buffer) = src_va;
    } else {
        BRIDGE_FIELD16(dest_va, XBOX_ANSI_STRING32, Length) = 0;
        BRIDGE_FIELD16(dest_va, XBOX_ANSI_STRING32, MaximumLength) = 0;
        BRIDGE_FIELD32(dest_va, XBOX_ANSI_STRING32, Buffer) = 0;
    }
    g_eax = 0;
}

/* -- RtlUnwind (ordinal 312, 4 args = 16 bytes) -------------------------
 *
 * VOID RtlUnwind(PVOID TargetFrame, PVOID TargetIp,
 *                PEXCEPTION_RECORD ExceptionRecord, PVOID ReturnValue);
 *
 * Discards the SEH registration frames between the current one and
 * TargetFrame, letting each handler run its __finally blocks on the way past,
 * and leaves fs:[0] pointing at TargetFrame. It holds the current
 * thread's NtTib.ExceptionList.
 *
 * Left unbridged this returned 0 without touching anything, which is not a
 * harmless stub: MSVC's _global_unwind2 calls it and then carries on as if the
 * frames were gone, so the chain kept pointing into stack that had already
 * been reused and the next dispatch walked records built out of live locals.
 *
 * The walk is bounded and checked rather than trusting the chain, since it
 * lives in guest stack memory that a title can corrupt: records must climb
 * toward the stack top, stay inside the stack, and stay 4-byte aligned. A
 * chain that breaks any of those is truncated instead of followed.
 */
#define XBOX_SEH_END_OF_CHAIN 0xFFFFFFFFu
#define XBOX_EXCEPTION_UNWINDING  0x02u
#define XBOX_EXCEPTION_EXIT_UNWIND 0x04u
#define XBOX_SEH_MAX_FRAMES 64

void bridge_RtlUnwind(void)
{
    uint32_t target_frame = STACK_ARG(0);
    uint32_t exc_record   = STACK_ARG(2);
    uint32_t reg          = BRIDGE_FIELD32(XBOX_FS_BASE, XBOX_KPCR_PREFIX, NtTib.ExceptionList);
    uint32_t prev_reg     = 0;
    uint32_t scratch      = 0;
    int      guard;

    /* An unwind with no record of its own still has to tell the handlers it
     * is an unwind, so synthesise one below the stack pointer. */
    if (!exc_record) {
        g_esp -= (uint32_t)sizeof(XBOX_EXCEPTION_RECORD);
        scratch = g_esp;
        memset(XBOX_TO_NATIVE_NONNULL(scratch), 0, sizeof(XBOX_EXCEPTION_RECORD));
        BRIDGE_FIELD32(scratch, XBOX_EXCEPTION_RECORD, ExceptionCode) = 0xC0000027u;   /* STATUS_UNWIND */
        exc_record = scratch;
    }
    BRIDGE_FIELD32(exc_record, XBOX_EXCEPTION_RECORD, ExceptionFlags) |= XBOX_EXCEPTION_UNWINDING
        | (target_frame ? 0u : XBOX_EXCEPTION_EXIT_UNWIND);

    for (guard = 0; guard < XBOX_SEH_MAX_FRAMES; guard++) {
        uint32_t next, handler;

        if (reg == XBOX_SEH_END_OF_CHAIN || reg == 0 || reg == target_frame)
            break;
        if ((reg & 3u) || reg < XBOX_STACK_BASE || reg >= XBOX_STACK_TOP)
            break;                       /* not a stack frame: chain is broken */
        if (prev_reg && reg <= prev_reg)
            break;                       /* not climbing: cycle or corruption */

        next    = BRIDGE_FIELD32(reg, XBOX_EXCEPTION_REGISTRATION, Next);
        handler = BRIDGE_FIELD32(reg, XBOX_EXCEPTION_REGISTRATION, Handler);

        /* Pop before dispatching. The handler may raise, and it must not see
         * its own frame still on the chain. */
        BRIDGE_FIELD32(XBOX_FS_BASE, XBOX_KPCR_PREFIX, NtTib.ExceptionList) = next;

        if (handler) {
            recomp_func_t fn = recomp_lookup(handler);
            if (!fn) fn = recomp_lookup_manual(handler);
            if (!fn) fn = recomp_lookup_kernel(handler);
            if (fn) {
                /* EXCEPTION_DISPOSITION handler(record, frame, context,
                 * dispatcher) -- cdecl, so the caller pops. */
                g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;
                g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;
                g_esp -= 4; BRIDGE_MEM32(g_esp) = reg;
                g_esp -= 4; BRIDGE_MEM32(g_esp) = exc_record;
                g_esp -= 4; BRIDGE_MEM32(g_esp) = 0;  /* return address */
                fn();
                /* 16, not 20: the handler's own `ret` has already taken the
                 * return address off, leaving just the four arguments for the
                 * caller to drop. Cleaning 20 leaves esp four bytes high, and
                 * every argument the unwound-into frame reads after that comes
                 * from one slot over. */
                g_esp += 16;
            }
        }

        prev_reg = reg;
        reg      = next;
    }

    /* Land on the target even if the walk stopped early: leaving fs:[0] on a
     * discarded frame is worse than losing a __finally. */
    if (target_frame && target_frame != XBOX_SEH_END_OF_CHAIN)
        BRIDGE_FIELD32(XBOX_FS_BASE, XBOX_KPCR_PREFIX, NtTib.ExceptionList) = target_frame;

    if (scratch)
        g_esp += 0x50;
}

/* ── RtlRaiseException (ordinal 302) ─────────────────────
 * VOID RtlRaiseException(PEXCEPTION_RECORD ExceptionRecord)
 *
 * Called by CRT / SEH code to raise structured exceptions.
 * On Xbox this triggers the kernel exception dispatcher.
 * For recompilation, we log and continue (no real SEH dispatch yet).
 */
void bridge_RtlRaiseException(void)
{
    uint32_t record_ptr = STACK_ARG(0);
    uint32_t code = record_ptr ? BRIDGE_FIELD32(record_ptr, XBOX_EXCEPTION_RECORD, ExceptionCode) : 0;

    static int raise_count = 0;
    raise_count++;
    if (raise_count <= 10) {
        recomp_log_i(RL_INFO, KERNEL, " RtlRaiseException: record=0x%08X code=0x%08X (#%d)\n",
                record_ptr, code, raise_count);
    }

    /* Handle float exceptions by clearing the FPU status.
     *
     * On the real Xbox, RtlRaiseException dispatches through the SEH chain.
     * For float exceptions (0xC0000090-0xC0000096), the CRT exception handler
     * clears the x87/SSE status word and continues execution. Without clearing,
     * the caller re-checks the FPU status, sees the exception still pending,
     * and re-raises in an infinite loop.
     *
     * _clearfp() clears both x87 and SSE exception flags on Windows x64.
     */
    if (code >= 0xC0000090u && code <= 0xC0000096u) {
        _clearfp();
    }

    g_eax = 0;
}

/* ── RtlInitUnicodeString (ordinal 290, 2 args)
 *
 * Mirror of the RtlInitAnsiString bridge: the guest UNICODE_STRING is
 * { USHORT Length; USHORT MaximumLength; 32-bit Buffer; } and the Buffer field
 * must carry the guest VA of the source, so the fields are written by hand
 * rather than letting the native xbox_* write a 64-bit host pointer into a
 * 4-byte guest slot. Lengths are in bytes (wide chars x2). */
void bridge_RtlInitUnicodeString(void)
{
    uint32_t dest_va = STACK_ARG(0);
    uint32_t src_va  = STACK_ARG(1);

    if (!dest_va) {
        g_eax = 0;
        return;
    }
    if (src_va) {
        const uint16_t *wp = (const uint16_t *)XBOX_TO_NATIVE(src_va);
        size_t bytes = 0;

        while (wp[bytes / 2])
            bytes += sizeof(uint16_t);
        if (bytes > 0xFFFE)
            bytes = 0xFFFE;
        BRIDGE_FIELD16(dest_va, XBOX_UNICODE_STRING32, Length) = (uint16_t)bytes;
        BRIDGE_FIELD16(dest_va, XBOX_UNICODE_STRING32, MaximumLength) = (uint16_t)(bytes + sizeof(uint16_t));
        BRIDGE_FIELD32(dest_va, XBOX_UNICODE_STRING32, Buffer) = src_va;
    } else {
        BRIDGE_FIELD16(dest_va, XBOX_UNICODE_STRING32, Length) = 0;
        BRIDGE_FIELD16(dest_va, XBOX_UNICODE_STRING32, MaximumLength) = 0;
        BRIDGE_FIELD32(dest_va, XBOX_UNICODE_STRING32, Buffer) = 0;
    }
    g_eax = 0;
}

/* ── RtlTimeFieldsToTime (ordinal 304, 2 args)
 * Counterpart of the routed RtlTimeToTimeFields: reads a XBOX_TIME_FIELDS and
 * writes a LARGE_INTEGER, both at caller-supplied guest addresses. */
void bridge_RtlTimeFieldsToTime(void)
{
    g_eax = (uint32_t)xbox_RtlTimeFieldsToTime(
        (PXBOX_TIME_FIELDS)XBOX_TO_NATIVE(STACK_ARG(0)),
        (PLARGE_INTEGER)XBOX_TO_NATIVE(STACK_ARG(1)));
}

/* ── RtlTimeToTimeFields (ordinal 305, 2 args) */
void bridge_RtlTimeToTimeFields(void)
{
    xbox_RtlTimeToTimeFields(
        (PLARGE_INTEGER)XBOX_TO_NATIVE(STACK_ARG(0)),
        (PXBOX_TIME_FIELDS)XBOX_TO_NATIVE(STACK_ARG(1)));
    g_eax = 0;
}

/* ── RtlRip (ordinal 352, 3 args)
 * The CRT rip/assert path. All three pointers are guest C strings, so each is
 * translated; nothing is written. */
void bridge_RtlRip(void)
{
    xbox_RtlRip((PCHAR)XBOX_TO_NATIVE(STACK_ARG(0)),
        (PCHAR)XBOX_TO_NATIVE(STACK_ARG(1)),
        (PCHAR)XBOX_TO_NATIVE(STACK_ARG(2)));
    g_eax = 0;
}

/* ── RtlAnsiStringToUnicodeString (ordinal 260, 3 args) ──────────────────
 *
 * NOT a call into xbox_RtlAnsiStringToUnicodeString. That one HeapAllocs on
 * the host heap and stores the resulting 64-bit host pointer into the guest
 * string's 4-byte Buffer field -- the memory-model mismatch. This bridge does
 * the whole conversion by hand:
 *
 *  - Source fields are read from the guest struct (Buffer at offset 4);
 *  - the destination stays wherever the title put it (non-allocating), or is
 *    carved from the guest heap (allocating) and its guest VA stored at
 *    offset 4;
 *  - conversion writes only at guest addresses.
 */
void bridge_RtlAnsiStringToUnicodeString(void)
{
    uint32_t dst_va  = STACK_ARG(0);
    uint32_t src_va  = STACK_ARG(1);
    uint32_t do_alloc = STACK_ARG(2);
    uint32_t s_len, s_buf_va, d_max, d_buf_va = 0;
    uint32_t unicode_bytes;
    int result;

    if (!dst_va || !src_va) {
        g_eax = 0xC000000Du;   /* STATUS_INVALID_PARAMETER */
        return;
    }
    s_len   = BRIDGE_FIELD16(src_va, XBOX_ANSI_STRING32, Length);
    s_buf_va = BRIDGE_FIELD32(src_va, XBOX_ANSI_STRING32, Buffer);
    if (!s_buf_va) {
        g_eax = 0xC000000Du;
        return;
    }
    unicode_bytes = (uint32_t)(s_len + 1) * sizeof(WCHAR);

    d_max = BRIDGE_FIELD16(dst_va, XBOX_UNICODE_STRING32, MaximumLength);
    if (do_alloc) {
        d_buf_va = xbox_HeapAlloc(unicode_bytes, 16, XBOX_HEAP_POOL);
        if (!d_buf_va) {
            g_eax = 0xC0000017u;   /* STATUS_NO_MEMORY */
            return;
        }
        BRIDGE_FIELD16(dst_va, XBOX_UNICODE_STRING32, MaximumLength) = (uint16_t)unicode_bytes;
        BRIDGE_FIELD32(dst_va, XBOX_UNICODE_STRING32, Buffer) = d_buf_va;
    } else {
        if (d_max < unicode_bytes) {
            g_eax = 0xC0000205u;   /* STATUS_BUFFER_OVERFLOW */
            return;
        }
        d_buf_va = BRIDGE_FIELD32(dst_va, XBOX_UNICODE_STRING32, Buffer);
        if (!d_buf_va) {
            g_eax = 0xC000000Du;
            return;
        }
    }

    result = MultiByteToWideChar(CP_ACP, 0,
        (const char*)XBOX_TO_NATIVE(s_buf_va), (int)s_len,
        (WCHAR*)XBOX_TO_NATIVE(d_buf_va), (int)(unicode_bytes / sizeof(WCHAR)));
    if (result > 0) {
        BRIDGE_FIELD16(dst_va, XBOX_UNICODE_STRING32, Length) = (uint16_t)(result * sizeof(WCHAR));
        ((WCHAR*)XBOX_TO_NATIVE(d_buf_va))[result] = 0;
        g_eax = 0;
    } else {
        g_eax = 0xC0000001u;   /* STATUS_UNSUCCESSFUL */
    }
}

/* ── RtlUnicodeStringToAnsiString (ordinal 308, 3 args)
 * Mirror of the ANSI→Unicode bridge above. */
void bridge_RtlUnicodeStringToAnsiString(void)
{
    uint32_t dst_va  = STACK_ARG(0);
    uint32_t src_va  = STACK_ARG(1);
    uint32_t do_alloc = STACK_ARG(2);
    uint32_t s_len, s_buf_va, d_max, d_buf_va = 0;
    uint32_t ansi_bytes;
    int result;

    if (!dst_va || !src_va) {
        g_eax = 0xC000000Du;
        return;
    }
    s_len   = BRIDGE_FIELD16(src_va, XBOX_UNICODE_STRING32, Length);
    s_buf_va = BRIDGE_FIELD32(src_va, XBOX_UNICODE_STRING32, Buffer);
    if (!s_buf_va) {
        g_eax = 0xC000000Du;
        return;
    }
    ansi_bytes = s_len / sizeof(WCHAR) + 1;

    d_max = BRIDGE_FIELD16(dst_va, XBOX_ANSI_STRING32, MaximumLength);
    if (do_alloc) {
        d_buf_va = xbox_HeapAlloc(ansi_bytes, 16, XBOX_HEAP_POOL);
        if (!d_buf_va) {
            g_eax = 0xC0000017u;
            return;
        }
        BRIDGE_FIELD16(dst_va, XBOX_ANSI_STRING32, MaximumLength) = (uint16_t)ansi_bytes;
        BRIDGE_FIELD32(dst_va, XBOX_ANSI_STRING32, Buffer) = d_buf_va;
    } else {
        if (d_max < ansi_bytes) {
            g_eax = 0xC0000205u;
            return;
        }
        d_buf_va = BRIDGE_FIELD32(dst_va, XBOX_ANSI_STRING32, Buffer);
        if (!d_buf_va) {
            g_eax = 0xC000000Du;
            return;
        }
    }

    result = WideCharToMultiByte(CP_ACP, 0,
        (const WCHAR*)XBOX_TO_NATIVE(s_buf_va), (int)(s_len / sizeof(WCHAR)),
        (char*)XBOX_TO_NATIVE(d_buf_va), (int)ansi_bytes, NULL, NULL);
    if (result > 0) {
        BRIDGE_FIELD16(dst_va, XBOX_ANSI_STRING32, Length) = (uint16_t)result;
        if ((uint16_t)result < d_max)
            ((char*)XBOX_TO_NATIVE(d_buf_va))[result] = 0;
        g_eax = 0;
    } else {
        g_eax = 0xC0000001u;
    }
}
