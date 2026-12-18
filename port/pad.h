/* Live controls and playback layered on the game's own XPP state. */
#ifndef JSRF_PAD_H
#define JSRF_PAD_H

#include <stdint.h>
#include "xinput_xbox.h"

/* Seconds since the first call: the clock the pad's log and the test hooks
 * in port/overrides/ share. */
double pad_now(void);

/* The host's pad state for a port, as the game will read it: the test
 * hooks' presses when they drive the pad, else the host's pad. 1 when the
 * port has a pad; port 0 always has one, idle when nothing is attached, so
 * the title never waits for a pad. */
int pad_read(uint32_t port, XBOX_INPUT_STATE *st);

uint32_t pad_after_state(uint32_t port, uint8_t *state);

/* Defined by port/overrides/input.c: the test hooks' part of the pad. At
 * the first read, pad_test_start loads their scripts; at every read,
 * pad_test_inputs fills *st and returns 1 while they drive the pad on that
 * port, else 0. */
void pad_test_start(void);
int pad_test_inputs(uint32_t port, XBOX_INPUT_STATE *st);

#endif
