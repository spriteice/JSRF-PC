/* Drives port/pad.c as the game's pad calls do, on a guest memory of its
 * own, with stand-ins for what pad.c reaches (tests/pad/run.py). */
#include <stdint.h>
#include <stdio.h>
#include <string.h>

#include "pad.h"

#define STATE    0x0400u

static uint8_t g_mem[0x1000];
static int g_bad;

#define CHECK(cond, ...) do { if (!(cond)) { printf("FAIL: " __VA_ARGS__); printf("\n"); g_bad = 1; } } while (0)
#define W32(a) (*(uint32_t *)(g_mem + (a)))
#define W16(a) (*(uint16_t *)(g_mem + (a)))
#define S16(a) (*(int16_t *)(g_mem + (a)))

/* The input layer: a host pad on the ports in g_host_ports. */
static int g_inits, g_starts;
static unsigned g_host_ports;
static XBOX_INPUT_STATE g_host;
void xbox_InputInit(void) { g_inits++; }
DWORD xbox_InputGetState(DWORD port, XBOX_INPUT_STATE *st)
{
    if (!(g_host_ports >> port & 1)) return 1;
    *st = g_host;
    return 0;
}
DWORD xbox_InputSetState(DWORD port, const XBOX_VIBRATION *v) { (void)port; (void)v; return 0; }

/* The free camera takes the right stick, the keys the left, when set; the
 * free camera notes the stick it was given. */
static int g_freecam_null, g_cam_on, g_keys_on;
static short g_cam_given;
void freecam_pad(unsigned port, short *rx, short *ry)
{
    (void)port;
    if (!rx || !ry) { g_freecam_null++; return; }
    g_cam_given = *rx;
    if (g_cam_on) { *rx = 111; *ry = -111; }
}
void kbmove_pad(unsigned port, short *lx, short *ly)
{
    (void)port;
    if (g_keys_on) { *lx = 222; *ly = -222; }
}

/* Photo mode (port/photo_mode.c) empties the pad the game reads, after the
 * free camera, while it holds the world: set. */
static int g_photo_on;
void photo_mode_pad(XBOX_INPUT_STATE *st)
{
    if (g_photo_on) memset(&st->Gamepad, 0, sizeof st->Gamepad);
}

/* Input playback (port/playback.c): told the pad with the keys' moves, before
 * the free camera takes its stick; while set, a recording's pad in its place,
 * on port 0, and port 1 with none. */
static int g_play_on, g_play_seen;
static XBOX_INPUT_STATE g_play_given;
int playback_pad(uint32_t port, XBOX_INPUT_STATE *st, int connected)
{
    g_play_seen = connected;
    g_play_given = *st;
    if (!g_play_on) return connected;
    if (port != 0) return 0;
    memset(st, 0, sizeof *st);
    st->dwPacketNumber = 99;
    st->Gamepad.bAnalogButtons[XBOX_BUTTON_X] = 255;
    st->Gamepad.sThumbLY = 32767;
    st->Gamepad.sThumbRX = 1234;
    return 1;
}

/* port/overrides/input.c's test hooks: a pad of their own on port 0 when set.
 */
static int g_hooks_on;
void pad_test_start(void) { g_starts++; }
int pad_test_inputs(uint32_t port, XBOX_INPUT_STATE *st)
{
    if (!g_hooks_on || port != 0) return 0;
    st->Gamepad.wButtons = XBOX_GAMEPAD_START;
    st->dwPacketNumber = 77;
    return 1;
}

static unsigned read_state(unsigned port)
{
    memcpy(g_mem + STATE, &g_host, 22);
    g_mem[STATE + 22] = 0xA5;
    unsigned result = pad_after_state(port, g_mem + STATE);
    CHECK(g_mem[STATE + 22] == 0xA5, "write beyond XPP's state");
    return result;
}

static void state(void)
{
    XBOX_INPUT_STATE raw;
    CHECK(pad_read(0, &raw) && !raw.Gamepad.wButtons && !pad_read(1, &raw),
          "photo mode keyboard fallback");
    /* The host's pad, at XINPUT_STATE's offsets. */
    memset(&g_host, 0, sizeof g_host);
    g_host.dwPacketNumber = 5;
    g_host.Gamepad.wButtons = XBOX_GAMEPAD_DPAD_UP | XBOX_GAMEPAD_BACK;
    for (int k = 0; k < 8; k++) g_host.Gamepad.bAnalogButtons[k] = (uint8_t)(10 + k);
    g_host.Gamepad.sThumbLX = 1; g_host.Gamepad.sThumbLY = 2;
    g_host.Gamepad.sThumbRX = 3; g_host.Gamepad.sThumbRY = 4;
    g_host_ports = 1;
    CHECK(read_state(0) == 0, "the host's pad refused");
    CHECK(W32(STATE) == 5 && W16(STATE + 4) == (XBOX_GAMEPAD_DPAD_UP | XBOX_GAMEPAD_BACK),
          "packet %u, buttons %04X", W32(STATE), W16(STATE + 4));
    for (int k = 0; k < 8; k++) CHECK(g_mem[STATE + 6 + k] == 10 + k, "analog button %d", k);
    CHECK(S16(STATE + 14) == 1 && S16(STATE + 16) == 2 && S16(STATE + 18) == 3 && S16(STATE + 20) == 4,
          "sticks %d %d %d %d", S16(STATE + 14), S16(STATE + 16), S16(STATE + 18), S16(STATE + 20));

    /* The free camera and the keys have the sticks after the host. */
    g_cam_on = g_keys_on = 1;
    read_state(0);
    CHECK(S16(STATE + 14) == 222 && S16(STATE + 16) == -222 && S16(STATE + 18) == 111 && S16(STATE + 20) == -111,
          "the free camera's and the keys' sticks: %d %d %d %d",
          S16(STATE + 14), S16(STATE + 16), S16(STATE + 18), S16(STATE + 20));
    /* ... and playback is told the state with the keys' stick, before the
     * free camera takes the host's right stick, so that it is recorded. */
    CHECK(g_play_seen == 1 && g_play_given.Gamepad.sThumbLX == 222 && g_play_given.Gamepad.sThumbRX == 3
          && g_play_given.Gamepad.wButtons == (XBOX_GAMEPAD_DPAD_UP | XBOX_GAMEPAD_BACK) && g_cam_given == 3,
          "playback was told %d, sticks %d %d, buttons %04X; the free camera given %d", g_play_seen,
          g_play_given.Gamepad.sThumbLX, g_play_given.Gamepad.sThumbRX, g_play_given.Gamepad.wButtons, g_cam_given);
    g_cam_on = g_keys_on = 0;

    /* Photo mode, while it holds the world: the game reads an empty pad, the
     * packet as it was; and the host's again once it lets go. */
    g_photo_on = 1;
    read_state(0);
    CHECK(W32(STATE) == 5 && W16(STATE + 4) == 0 && S16(STATE + 14) == 0 && S16(STATE + 16) == 0
          && S16(STATE + 18) == 0 && S16(STATE + 20) == 0,
          "photo mode: packet %u, buttons %04X, sticks %d %d %d %d", W32(STATE), W16(STATE + 4),
          S16(STATE + 14), S16(STATE + 16), S16(STATE + 18), S16(STATE + 20));
    for (int k = 0; k < 8; k++) CHECK(g_mem[STATE + 6 + k] == 0, "photo mode: analog button %d", k);
    CHECK(g_play_given.Gamepad.wButtons == (XBOX_GAMEPAD_DPAD_UP | XBOX_GAMEPAD_BACK),
          "photo mode: playback wasn't told the host's pad (buttons %04X)", g_play_given.Gamepad.wButtons);
    g_photo_on = 0;
    read_state(0);
    CHECK(W16(STATE + 4) == (XBOX_GAMEPAD_DPAD_UP | XBOX_GAMEPAD_BACK) && g_mem[STATE + 6] == 10
          && S16(STATE + 14) == 1 && S16(STATE + 20) == 4,
          "after photo mode: buttons %04X, A %u, sticks %d %d", W16(STATE + 4), g_mem[STATE + 6],
          S16(STATE + 14), S16(STATE + 20));

    /* A recording's pad in place of the host's, and the free camera given
     * its right stick; a port it says has no pad has none, the free camera
     * told so, and one with no host pad has the recording's. */
    g_play_on = 1;
    read_state(0);
    CHECK(W32(STATE) == 99 && W16(STATE + 4) == 0 && g_mem[STATE + 6 + XBOX_BUTTON_X] == 255
          && S16(STATE + 16) == 32767 && S16(STATE + 14) == 0 && S16(STATE + 18) == 1234 && g_cam_given == 1234,
          "the recording's pad: packet %u, buttons %04X, X %u, sticks %d %d %d; the free camera given %d",
          W32(STATE), W16(STATE + 4), g_mem[STATE + 6 + XBOX_BUTTON_X], S16(STATE + 14), S16(STATE + 16),
          S16(STATE + 18), g_cam_given);
    g_host_ports = 3;
    g_freecam_null = 0;
    CHECK(read_state(1) == 0x48F && g_freecam_null == 1,
          "port 1: the recording has no pad there, or the free camera wasn't told");
    g_host_ports = 0;
    CHECK(read_state(0) == 0 && W32(STATE) == 99,
          "port 0 with no host pad: not the recording's");
    g_host_ports = 1;
    g_play_on = 0;

    /* The test hooks' pad, over the host's, on port 0. */
    g_hooks_on = 1;
    read_state(0);
    CHECK(W32(STATE) == 77 && W16(STATE + 4) == XBOX_GAMEPAD_START && g_mem[STATE + 6] == 0 && S16(STATE + 14) == 0,
          "the test hooks' pad: packet %u, buttons %04X", W32(STATE), W16(STATE + 4));
    g_hooks_on = 0;
    CHECK(g_inits == 0 && g_starts == 1, "started again: %d and %d", g_inits, g_starts);
}

int main(void)
{
    state();
    if (g_bad) return 1;
    printf("pad: all cases pass\n");
    return 0;
}
