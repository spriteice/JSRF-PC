/**
 * kernel_handle.c - The guest's handles, and the check on its out-pointers
 *
 * The handle table, which maps the 32-bit tokens the guest keeps in its
 * memory to host HANDLEs and back, and bridge_out_ok, which a bridge asks
 * before it writes through a pointer the title chose.
 *
 * Moved out of kernel_bridge.c as it was, so that it can be linked and tested
 * on its own.
 */

#include "kernel.h"
#include "platform/switches.h"
#include <string.h>
#include "xbox_memory_layout.h"
#include "kernel_bridge.h"
#include "recomp_icall_feedback.h"
#include "platform/host_info.h"
#include <stdio.h>
#include <stdlib.h>
#include <float.h>
#include <unistd.h>   /* usleep */
#include "platform/recomp_log.h"

/* A guest pointer the TITLE chose, about to be written through.
 *
 * BRIDGE_MEM32 adds the base and stores, and will happily store through
 * anything: an unmapped address, or -- on arm64, where this matters much
 * more than it did on x86 -- an odd one, which is a SIGBUS and takes the
 * whole process down. A title that hands a bridge a bad out-pointer has
 * already gone wrong somewhere earlier, and killing the process at the
 * store destroys the evidence of where. The real kernel would return
 * STATUS_ACCESS_VIOLATION and let the title carry on to whatever it does
 * with a failed call, which is both more faithful and far more debuggable.
 *
 * So: refuse the store, name the caller once per distinct address, and let
 * the bridge return failure. The name is the point -- a crash in
 * ObReferenceObjectByHandle says nothing about which of the title's calls
 * produced the bad pointer, but a line naming the bridge and the value does.
 * 0xC0000001 as an out-pointer, for instance, is STATUS_UNSUCCESSFUL being
 * used as an address, which says the bug is a caller that did not check a
 * result -- not anything wrong in the bridge that crashed. */
int bridge_out_ok(uint32_t va, uint32_t bytes, const char *who)
{
    size_t mapped = xbox_GetMappedSize();
    if (va && (va & 3u) == 0 && mapped && (uint64_t)va + bytes <= (uint64_t)mapped)
        return 1;
    { static uint32_t said[32]; static int n; int i;
      for (i = 0; i < n; i++) if (said[i] == va) return 0;
      if (n < 32) {
          said[n++] = va;
          recomp_log_i(RL_ERROR, KERNEL, " %s: out pointer 0x%08X is not a writable "
                          "guest address -- refusing the store, returning "
                          "failure%s\n", who, va,
                  va == 0xC0000001u ? " (that value is STATUS_UNSUCCESSFUL:"
                                      " a caller used a failed result as a"
                                      " pointer)" : "");
      } }
    return 0;
}

/*
 * Handle table.
 *
 * Xbox memory only has 32-bit handle slots, but native HANDLEs are 64-bit
 * pointers (win32_compat objects, or real Win32 handles on Windows). Map
 * 32-bit tokens <-> native HANDLEs so a handle survives a round-trip through
 * Xbox memory. Tokens carry a tag in the high byte so they never collide
 * with the synthetic handles (0xDEAD0001 / 0xBEEF0010) used elsewhere.
 */
#define BRIDGE_HANDLE_MASK 0x00FFFFFFu
#define BRIDGE_HANDLE_MAX  16384
static HANDLE s_handle_table[BRIDGE_HANDLE_MAX];

static uint32_t bridge_handle_token(HANDLE h)
{
    int i, used = 0;
    if (!h || h == INVALID_HANDLE_VALUE) return 0;

    /* A fresh slot every time, deliberately.
     *
     * This used to scan for an existing slot holding the same HANDLE and hand
     * back its token. That is a reasonable-looking optimisation and it aliases
     * unrelated objects, because a host HANDLE is a pointer and pointers get
     * recycled. The sequence that broke the game: the title opens a thread and
     * never closes it, so its slot keeps a pointer to a freed object; the host
     * allocator later reuses that exact address for a FILE; the scan matches
     * it; and from then on the title's thread token and the new file token are
     * the same number, pointing at the file.
     *
     * Caught in the act -- NtSuspendThread(handle 0x48000004 -> 0xa2417d400)
     * where 0xa2417d400 is, in the same log, the handle just returned by
     * opening Z:\Media\Cache\DmCache04.tbl. The suspend fails, the title's
     * CRT retries it forever, and on the stalled launches the title gives up
     * and writes JSRF_FATAL.ERR -- a file that appears in failing runs and in
     * no healthy one.
     *
     * With a fresh slot, a token always refers to the object it was made for.
     * A stale token now points at a freed handle and fails loudly, which is a
     * bug worth seeing, rather than quietly operating on somebody else's file.
     * Slots are returned by NtClose, so the table does not grow without bound;
     * the high-water mark is reported in case a title leaks enough to matter. */
    for (i = 1; i < BRIDGE_HANDLE_MAX; i++) {
        if (s_handle_table[i]) { used++; continue; }
        s_handle_table[i] = h;
        { static int hw;
          if (used > hw + 1024) { hw = used;
              recomp_log_i(RL_INFO, BRIDGE, " handle table now holding %d live "
                              "handles\n", used); } }
        return BRIDGE_HANDLE_TAG | (uint32_t)i;
    }
    recomp_log_i(RL_ERROR, BRIDGE, " handle table full\n");
    return 0;
}


/* A host pointer on its way into a 32-bit guest slot.
 *
 * The guest is a 32-bit program: every pointer it stores has 32 bits to live
 * in. A few kernel calls hand back native pointers -- an object, an IRP --
 * and on a 64-bit host those do not fit. Truncating gives the guest an
 * address that looks plausible and belongs to nothing, and it faults on it
 * later somewhere with no connection to the call that produced it. A native
 * arm64 run died on exactly that shape of pointer, intermittently, after
 * rendering a full frame.
 *
 * Whether these particular calls are the source is a question with an answer,
 * so this says when it happens rather than assuming. Truncation still occurs
 * -- changing what the guest is handed needs the matching change wherever it
 * hands it back, and that is not a guess to make blind -- but it stops being
 * silent.
 */
uint32_t bridge_truncate_ptr(void *p, const char *what)
{
    uintptr_t v = (uintptr_t)p;
    if ((uintptr_t)(uint32_t)v != v) {
        static const char *seen[8];
        static int n;
        int i;
        for (i = 0; i < n; i++) if (seen[i] == what) return (uint32_t)v;
        if (n < 8) seen[n++] = what;
        recomp_log_i(RL_WARN, BRIDGE, " WARNING: %s returned host pointer %p, "
                "truncated to 0x%08X for the guest -- it will fault if it "
                "dereferences that\n", what, p, (uint32_t)v);
    }
    return (uint32_t)v;
}

/* Store a native HANDLE into a 32-bit Xbox memory slot (as a token). */
void bridge_write_handle(uint32_t handle_va, HANDLE h)
{
    if (handle_va)
        BRIDGE_MEM32(handle_va) = bridge_handle_token(h);
}

/* Resolve a 32-bit Xbox handle slot back to a native HANDLE. */
static HANDLE bridge_read_handle(uint32_t va)
{
    uint32_t token = BRIDGE_MEM32(va);
    if ((token & 0xFF000000u) == BRIDGE_HANDLE_TAG) {
        uint32_t i = token & BRIDGE_HANDLE_MASK;
        return (i > 0 && i < BRIDGE_HANDLE_MAX) ? s_handle_table[i] : NULL;
    }
    /* Untagged value: synthetic/dummy handle -- pass through unchanged. */
    return (HANDLE)(uintptr_t)token;
}

/* Resolve a token to a HANDLE and release its table slot (for NtClose). */
/* Resolve a handle token passed BY VALUE, without consuming it.
 *
 * Three accessors, easily confused, and confusing two of them broke all file
 * I/O: bridge_read_handle(va) reads a token *from memory* and suits a PHANDLE
 * out-parameter; bridge_take_handle(token) resolves and CLEARS the table slot,
 * which is NtClose semantics; this one resolves and leaves the slot alone,
 * which is what every by-value HANDLE argument needs.
 *
 * NtSetInformationFile and friends take the handle by value, but were calling
 * bridge_read_handle on it -- dereferencing the token as if it were an address.
 * Halo created its save file successfully and then failed the very next call,
 * which surfaced as "couldn't open or create saved game file". */
HANDLE bridge_resolve_handle(uint32_t token)
{
    if ((token & 0xFF000000u) == BRIDGE_HANDLE_TAG) {
        uint32_t i = token & BRIDGE_HANDLE_MASK;
        return (i > 0 && i < BRIDGE_HANDLE_MAX) ? s_handle_table[i] : NULL;
    }
    /* NT pseudo-handles: -2 is the calling thread, -1 the process. The
     * guest value is 32-bit, so it must be widened here rather than compared
     * against the host's (HANDLE)-2 downstream. */
    if (token == 0xFFFFFFFEu) return GetCurrentThread();
    if (token == 0xFFFFFFFFu) return GetCurrentProcess();
    /* Untagged: synthetic/dummy handle -- pass through unchanged. */
    return (HANDLE)(uintptr_t)token;
}

HANDLE bridge_take_handle(uint32_t token)
{
    if ((token & 0xFF000000u) == BRIDGE_HANDLE_TAG) {
        uint32_t i = token & BRIDGE_HANDLE_MASK;
        if (i > 0 && i < BRIDGE_HANDLE_MAX) {
            HANDLE h = s_handle_table[i];
            s_handle_table[i] = NULL;
            return h;
        }
    }
    return NULL;   /* untagged -> not a table handle, do not close */
}
