/* The guest's callers, read from its stack (guest_callers.c).
 *
 * Everything that names who reached a crash, a check, a contended lock or a
 * bad request reads them here, so there is one rule for what counts as a
 * return address, and it comes from the title, not from one game's numbers.
 * No other header is needed: the generated code's header can be included
 * beside this one.
 */
#ifndef GUEST_CALLERS_H
#define GUEST_CALLERS_H

#include <stdint.h>

/* Registered once before starting workers. Each slot begins with a guard. */
void xbox_guest_stack_layout(uint32_t start, uint32_t stride, uint32_t count, uint32_t guard);
int xbox_guest_stack_word(uint32_t esp, int index);

/* Whether va is a return address the title's code can have pushed: inside
 * its executable sections (g_xbox_code_lo to g_xbox_code_hi, from the XBE),
 * with a near call ending just before it. */
int xbox_is_return_address(uint32_t va);

/* The return addresses among the words from esp + 4 * first, for `words`
 * words, innermost first: up to `most` of them into va[], and into at[]
 * (which may be NULL) the word each was in, counted from esp. Returns how
 * many. None while the title's code isn't known yet, or with no guest stack.
 * Scans inside a guarded stack never leave its usable pages. Elsewhere
 * the caller must supply mapped memory. */
int xbox_guest_callers(uint32_t esp, int first, int words, uint32_t *va, int *at, int most);

/* The same, from esp, logged a line each: "    [esp+24  ] 0x0002D8D0". */
void xbox_log_guest_callers(uint32_t esp, int words, int most);

#endif
