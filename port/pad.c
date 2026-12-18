/* Host controls applied at JSRF's XInputGetState return. */
#include "pad.h"
#include "platform/switches.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "freecam.h"
#include "keyboard_move.h"
#include "photo_mode.h"
#include "playback.h"
#include "platform/host_clock.h"
#include "platform/recomp_log.h"

#define XPP_ERROR_DEVICE_NOT_CONNECTED 0x48Fu
_Static_assert(sizeof(XBOX_GAMEPAD) == 18, "XPP copies 18 bytes after the packet number");

double pad_now(void)
{
    static int64_t origin = -1;
    return host_clock_elapsed_seconds(&origin);
}

static int scripted(uint32_t port, XBOX_INPUT_STATE *st)
{
    static int started;
    if (!started) { started = 1; pad_test_start(); }
    memset(st, 0, sizeof *st);
    return pad_test_inputs(port, st);
}

/* Photo mode also reads raw input while the title is paused. */
int pad_read(uint32_t port, XBOX_INPUT_STATE *st)
{
    if (scripted(port, st)) return 1;
    if (xbox_InputGetState(port, st) == 0) return 1;
    return port == 0;   /* port 0 always "present", idle, so the title never waits for a pad */
}

/* XPP has already copied its packet and report. Only touch the 22 bytes
 * the guest wrote, regardless of trailing padding in XBOX_INPUT_STATE. */
uint32_t pad_after_state(uint32_t port, uint8_t *state)
{
    XBOX_INPUT_STATE s;
    static uint16_t last_btn;
    static uint8_t last_a;
    if (!scripted(port, &s)) {
        memcpy(&s.dwPacketNumber, state, 4);
        memcpy(&s.Gamepad, state + 4, sizeof s.Gamepad);
    }
    kbmove_pad(port, &s.Gamepad.sThumbLX, &s.Gamepad.sThumbLY);
    int connected = playback_pad(port, &s, 1);
    if (!connected) {
        freecam_pad(port, NULL, NULL);
        return XPP_ERROR_DEVICE_NOT_CONNECTED;
    }
    freecam_pad(port, &s.Gamepad.sThumbRX, &s.Gamepad.sThumbRY);   /* the free camera's, while it steers */
    photo_mode_pad(&s);                     /* none of it, while photo mode holds the world */
    memcpy(state, &s.dwPacketNumber, 4);
    memcpy(state + 4, &s.Gamepad, sizeof s.Gamepad);
    if (sw_given(SW_JSRF_DBG) && (s.Gamepad.wButtons != last_btn || s.Gamepad.bAnalogButtons[0] != last_a)) {
        last_btn = s.Gamepad.wButtons; last_a = s.Gamepad.bAnalogButtons[0];
        recomp_log(RL_INFO, PAD, " state buttons=%04X A=%u B=%u X=%u Y=%u\n", last_btn, last_a,
                s.Gamepad.bAnalogButtons[1], s.Gamepad.bAnalogButtons[2], s.Gamepad.bAnalogButtons[3]);
    }
    return 0;
}
