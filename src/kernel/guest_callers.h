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

/* Whether va is a return address the title's code can have pushed: inside
 * its executable sections (g_xbox_code_lo to g_xbox_code_hi, from the XBE),
 * with a near call ending just before it. */
int xbox_is_return_address(uint32_t va);

/* The return addresses among the words from esp + 4 * first, for `words`
 * words, innermost first: up to `most` of them into va[], and into at[]
 * (which may be NULL) the word each was in, counted from esp. Returns how
 * many. None while the title's code isn't known yet, or with no guest stack.
 * The words are read without a check, so the caller knows they are mapped. */
int xbox_guest_callers(uint32_t esp, int first, int words, uint32_t *va, int *at, int most);

/* The same, from esp, logged a line each: "    [esp+24  ] 0x0002D8D0". */
void xbox_log_guest_callers(uint32_t esp, int words, int most);

#endif
