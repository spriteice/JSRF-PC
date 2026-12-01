/* The pad: the XDK's pad API answered from port/pad.c, the test hooks for
 * unattended runs (the pad script and the autopilot), and the keys' way at
 * the player manager's update. Moved from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "xinput_xbox.h"
#include "keyboard_move.h"
#include "pad.h"

/* ======================================================================
 * XInput HLE (XPP section)
 *
 * The XDK's pad API, replaced: its eight entry points are at the end of
 * this section, each calling port/pad.c, which says why. Before them, the
 * test hooks for unattended runs, which reach the pad through pad.c's
 * pad_test_start and pad_test_inputs (below, after auto_step):
 * JSRF_PAD_SCRIPT="20 START;26 A;30 A" presses buttons on a schedule
 * (seconds since start, 250 ms per press), and the autopilot steers.
 *
 *   0x001BD5FF  XGetDevices(type)                        stdcall 4
 *   0x001BD621  XGetDeviceChanges(type, &ins, &rem)      stdcall 12
 *   0x001C3BA1  XInputOpen(type, port, slot, polling)    stdcall 16
 *   0x001C3C16  XInputClose(h)                           stdcall 4
 *   0x001C3C22  XInputGetCapabilities(h, caps)           stdcall 8
 *   0x001C3E14  XInputGetState(h, state)                 stdcall 8
 *   0x001C3E85  XInputSetState(h, feedback)              stdcall 8
 *   0x001C3EBD  XInputPoll(h)                            stdcall 4
 * ====================================================================== */

#define PAD_SCRIPT_STEPS 64
#define PAD_SCRIPT_NAME  16       /* a step's name, its 0 included */
#define PAD_SCRIPT_TAP   0.25     /* seconds a step holds, unless it says */
static struct { double t, dur; uint16_t buttons; uint8_t analog[8];
                int16_t axis[4]; int has_axis; char name[PAD_SCRIPT_NAME]; int said; } s_pad_script[PAD_SCRIPT_STEPS];
static int s_pad_script_n = -1;
static void pad_script_load(void)
{
    const char *s = sw_text(SW_JSRF_PAD_SCRIPT);
    s_pad_script_n = 0;
    if (!s) return;
    while (*s && s_pad_script_n < PAD_SCRIPT_STEPS) {
        char name[PAD_SCRIPT_NAME] = {0}; double t; int k = 0;
        while (*s == ' ' || *s == ';') s++;
        if (!*s) break;
        t = strtod(s, (char **)&s);
        while (*s == ' ') s++;
        while (*s && *s != ';' && *s != ' ' && k < PAD_SCRIPT_NAME - 1) name[k++] = *s++;
        s_pad_script[s_pad_script_n].t = t;
        s_pad_script[s_pad_script_n].dur = PAD_SCRIPT_TAP;
        s_pad_script[s_pad_script_n].buttons = 0;
        s_pad_script[s_pad_script_n].said = 0;
        s_pad_script[s_pad_script_n].has_axis = 0;
        memset(s_pad_script[s_pad_script_n].axis, 0, sizeof s_pad_script[0].axis);
        /* "NAME@secs" holds for that long instead of a 250 ms tap. */
        { char *at = strchr(name, '@');
          if (at) { *at = 0; s_pad_script[s_pad_script_n].dur = atof(at + 1); } }
        memcpy(s_pad_script[s_pad_script_n].name, name, sizeof name);
        memset(s_pad_script[s_pad_script_n].analog, 0, sizeof s_pad_script[0].analog);
        /* Sticks: LX+ LX- LY+ LY- RX+ RX- RY+ RY-, full deflection, or a
         * percentage after the sign ("LY+60"). Y is up, as on the pad. */
        if ((name[0] == 'L' || name[0] == 'R') && (name[1] == 'X' || name[1] == 'Y')
            && (name[2] == '+' || name[2] == '-')) {
            int ax = (name[0] == 'R' ? 2 : 0) + (name[1] == 'Y' ? 1 : 0);
            int pct = name[3] ? atoi(name + 3) : 100;
            long v;
            if (pct < 0) pct = 0;
            if (pct > 100) pct = 100;
            v = (long)pct * INT16_MAX / 100;
            s_pad_script[s_pad_script_n].axis[ax] = (int16_t)(name[2] == '-' ? -v : v);
            s_pad_script[s_pad_script_n].has_axis = 1;
        }
        if (!strcmp(name, "START")) s_pad_script[s_pad_script_n].buttons = XBOX_GAMEPAD_START;
        else if (!strcmp(name, "BACK")) s_pad_script[s_pad_script_n].buttons = XBOX_GAMEPAD_BACK;
        else if (!strcmp(name, "UP")) s_pad_script[s_pad_script_n].buttons = XBOX_GAMEPAD_DPAD_UP;
        else if (!strcmp(name, "DOWN")) s_pad_script[s_pad_script_n].buttons = XBOX_GAMEPAD_DPAD_DOWN;
        else if (!strcmp(name, "LEFT")) s_pad_script[s_pad_script_n].buttons = XBOX_GAMEPAD_DPAD_LEFT;
        else if (!strcmp(name, "RIGHT")) s_pad_script[s_pad_script_n].buttons = XBOX_GAMEPAD_DPAD_RIGHT;
        else if (!strcmp(name, "A")) s_pad_script[s_pad_script_n].analog[XBOX_BUTTON_A] = UINT8_MAX;
        else if (!strcmp(name, "B")) s_pad_script[s_pad_script_n].analog[XBOX_BUTTON_B] = UINT8_MAX;
        else if (!strcmp(name, "X")) s_pad_script[s_pad_script_n].analog[XBOX_BUTTON_X] = UINT8_MAX;
        else if (!strcmp(name, "Y")) s_pad_script[s_pad_script_n].analog[XBOX_BUTTON_Y] = UINT8_MAX;
        else if (!strcmp(name, "LT")) s_pad_script[s_pad_script_n].analog[XBOX_BUTTON_LTRIGGER] = UINT8_MAX;
        else if (!strcmp(name, "RT")) s_pad_script[s_pad_script_n].analog[XBOX_BUTTON_RTRIGGER] = UINT8_MAX;
        s_pad_script_n++;
    }
    recomp_log("[PAD] script: %d scheduled presses\n", s_pad_script_n);
}
/* ---- autopilot for headless runs: JSRF_AUTOPILOT="t:x,z;t:x,z;...".
 * Waypoints are taken in order. Once a waypoint's time t has come (same
 * clock as JSRF_PAD_SCRIPT), the left stick steers the player toward world
 * (x, z), relative to where the follow camera looks, until the player is
 * within 12 units (or 40 s pass). The stick is recomputed every frame from
 * the camera update (sub_000A5070), so the loop closes through the game's
 * own camera-relative controls. Off unless the variable is set. */
#define AUTO_WAYPOINTS 16
static struct { double t, t_on, t_done; float x, z; int state; char btn[8]; } s_auto[AUTO_WAYPOINTS];  /* 0 waiting, 1 active, 2 done */
int s_auto_n = -1;
static int16_t s_auto_lx, s_auto_ly;
/* JSRF_TALK_AUTO_A=1: while the follow camera is in talk mode, tap A every
 * TALK_AUTO_A_EVERY seconds to page through the conversation. */
static int s_talk_auto_a = -1;
#define CAM_MODE_TALK     12u      /* the follow camera's talk mode */
#define TALK_AUTO_A_EVERY 2.0
#define TALK_AUTO_A_HOLD  0.2      /* how long each tap is held */
#define TALK_AUTO_A_NEVER 1e30   /* no end */
#define AUTO_PRESS_EVERY  1.5      /* a waypoint's button, pressed three times on arrival this far apart, */
#define AUTO_PRESS_HOLD   0.3      /*   each held this long */
static double s_talk_auto_a_until = TALK_AUTO_A_NEVER;
volatile uint32_t s_cam_mode_now;
static int s_auto_live;
static void auto_load(void)
{
    const char *s = sw_text(SW_JSRF_AUTOPILOT);
    s_auto_n = 0;
    if (!s) return;
    while (*s && s_auto_n < AUTO_WAYPOINTS) {
        double t; float x, z; int used = 0;
        while (*s == ' ' || *s == ';') s++;
        if (!*s) break;
        if (sscanf(s, "%lf:%f,%f%n", &t, &x, &z, &used) != 3 || used <= 0) break;
        s_auto[s_auto_n].t = t; s_auto[s_auto_n].x = x; s_auto[s_auto_n].z = z;
        s_auto[s_auto_n].state = 0; s_auto[s_auto_n].t_on = 0; s_auto[s_auto_n].t_done = 0;
        memset(s_auto[s_auto_n].btn, 0, sizeof s_auto[0].btn);
        s += used;
        /* "t:x,z:RT" -- on arrival, tap that button three times, 1.5 s apart */
        if (*s == ':') {
            int k = 0; s++;
            while (*s && *s != ';' && *s != ' ' && k < (int)sizeof s_auto[0].btn - 1) s_auto[s_auto_n].btn[k++] = *s++;
        }
        s_auto_n++;
    }
    recomp_log("[AUTO] %d waypoints\n", s_auto_n);
}
/* JSRF_TELEPORT="t:x,y,z" -- once, at time t, put the player at (x, y, z).
 * Test-only shortcut to a spot the autopilot cannot path to. */
void teleport_step(float *chw)
{
    static int state = -1; static double t; static float x, y, z;
    if (state < 0) {
        const char *s = sw_text(SW_JSRF_TELEPORT);
        state = (s && sscanf(s, "%lf:%f,%f,%f", &t, &x, &y, &z) == 4) ? 1 : 0;
    }
    if (state != 1 || pad_now() < t) return;
    state = 2;
    recomp_log("[TELEPORT] t=%.1f (%.1f %.1f %.1f) -> (%.1f %.1f %.1f)\n", pad_now(),
            chw[CHR_POSITION / 4], chw[CHR_POSITION / 4 + 1], chw[CHR_POSITION / 4 + 2], x, y, z);
    chw[CHR_POSITION / 4] = x; chw[CHR_POSITION / 4 + 1] = y; chw[CHR_POSITION / 4 + 2] = z;
}
/* JSRF_CANS="t:n" -- once, at time t, give the player n spray cans
 * (char +0xFA0; sub_0007FC90 checks it against the boost cost, sub_0007FC60
 * takes the cost away). Test-only: the boost dash needs ten.
 * Every frame: log the boost timer (char +0xE60, set from the character's
 * parameters when B starts a boost, sub_0009C6A5) starting and ending. */
extern void nv2a_gl_dump_burst(int shots, int every);
extern void nv2a_gl_trace_frames(int n);
extern uint32_t nv2a_gl_flips(void);
void test_hooks_step(uint8_t *ch)
{
    static int cans_state = -1; static double cans_t; static int cans_n;
    static uint32_t last_timer;
    uint32_t *cw = (uint32_t *)ch;
    uint32_t timer;
    if (cans_state < 0) {
        const char *s = sw_text(SW_JSRF_CANS);
        cans_state = (s && sscanf(s, "%lf:%d", &cans_t, &cans_n) == 2) ? 1 : 0;
    }
    if (cans_state == 1 && pad_now() >= cans_t) {
        cans_state = 2;
        recomp_log("[CANS] t=%.1f cans %d -> %d\n", pad_now(), (int)cw[CHR_CANS / 4], cans_n);
        cw[CHR_CANS / 4] = (uint32_t)cans_n;
    }
    timer = cw[CHR_BOOST_TIMER / 4];
    if (timer != last_timer && (timer == 0 || last_timer == 0))
        recomp_log("[BOOST] t=%.2f flip %u boost %s: timer %u cans %d\n",
                pad_now(), nv2a_gl_flips(), timer ? "starts" : "ends", timer,
                (int)cw[CHR_CANS / 4]);
    last_timer = timer;
}

/* JSRF_TRACE_AT="t:frames[:shots,every][;t:frames[:shots,every]...]" (test
 * only): at each time t, log every render pass for that many frames and
 * capture a burst of frames -- up to eight of them, in time order, so one
 * run can photograph the title, the menus and the level. */
static void trace_at_step(void)
{
    static int n = -1, cur; static double t[8]; static int frames[8], shots[8], every[8];
    if (n < 0) {
        const char *e = sw_text(SW_JSRF_TRACE_AT);
        n = 0;
        while (e && *e && n < 8) {
            shots[n] = 0; every[n] = 1;
            if (sscanf(e, "%lf:%d:%d,%d", &t[n], &frames[n], &shots[n], &every[n]) >= 2) n++;
            e = strchr(e, ';');
            if (e) e++;
        }
    }
    if (cur >= n || pad_now() < t[cur]) return;
    recomp_log("[TRACE] t=%.1f tracing %d frames, %d shots every %d\n", pad_now(),
            frames[cur], shots[cur], every[cur]);
    nv2a_gl_trace_frames(frames[cur]);
    if (shots[cur] > 0) nv2a_gl_dump_burst(shots[cur], every[cur]);
    cur++;
}
#define AUTO_REACHED     12.0   /* a waypoint this near is reached */
#define AUTO_GIVE_UP     40.0   /* seconds before one not reached is given up */
#define AUTO_NO_HEADING  1e-3   /* a camera looking this nearly straight down gives no heading */
#define AUTO_NO_WAY      1e-6   /* nor a waypoint straight up or down */
#define AUTO_SLOW_FROM   40.0   /* nearer than this the stick eases off, */
#define AUTO_CREEP_FROM  16.0   /*   and nearer than this it creeps, */
#define AUTO_CREEP       0.4    /*   at this much of the stick */
void auto_step(const float *camf, const float *chf)
{
    static double next_say;
    double now, dx, dz, dist, fx, fz, fl, rx, rz, sx, sy, sl, scale;
    int i, cur = -1;
    if (s_auto_n < 0) auto_load();
    if (s_auto_n <= 0) return;
    now = pad_now();
    for (i = 0; i < s_auto_n; i++)
        if (s_auto[i].state != 2) { if (now >= s_auto[i].t) cur = i; break; }
    if (cur < 0) { s_auto_live = 0; return; }
    dx = s_auto[cur].x - chf[CHR_POSITION / 4];
    dz = s_auto[cur].z - chf[CHR_POSITION / 4 + 2];
    dist = sqrt(dx * dx + dz * dz);
    if (s_auto[cur].state == 0) {
        s_auto[cur].state = 1; s_auto[cur].t_on = now;
        recomp_log("[AUTO] t=%.1f waypoint %d: heading for (%.0f, %.0f) from (%.1f, %.1f), %.0f units\n",
                now, cur, s_auto[cur].x, s_auto[cur].z, chf[CHR_POSITION / 4], chf[CHR_POSITION / 4 + 2], dist);
    }
    if (dist < AUTO_REACHED || now - s_auto[cur].t_on > AUTO_GIVE_UP) {
        s_auto[cur].state = 2; s_auto_live = 0; s_auto[cur].t_done = now;
        recomp_log("[AUTO] t=%.1f waypoint %d %s at (%.1f %.1f %.1f)\n", now, cur,
                dist < AUTO_REACHED ? "reached" : "GAVE UP",
                chf[CHR_POSITION / 4], chf[CHR_POSITION / 4 + 1], chf[CHR_POSITION / 4 + 2]);
        return;
    }
    fx = camf[CAM_VIEW_TARGET / 4] - camf[CAM_VIEW_EYE / 4];
    fz = camf[CAM_VIEW_TARGET / 4 + 2] - camf[CAM_VIEW_EYE / 4 + 2];
    fl = sqrt(fx * fx + fz * fz);
    if (!(fl > AUTO_NO_HEADING)) { s_auto_live = 0; return; }
    fx /= fl; fz /= fl;
    rx = fz; rz = -fx;                          /* left-handed: right of forward */
    sx = (dx * rx + dz * rz) / dist;
    sy = (dx * fx + dz * fz) / dist;
    sl = sqrt(sx * sx + sy * sy);
    if (!(sl > AUTO_NO_WAY)) { s_auto_live = 0; return; }
    scale = INT16_MAX / sl;
    if (dist < AUTO_SLOW_FROM) scale *= (dist < AUTO_CREEP_FROM ? AUTO_CREEP : dist / AUTO_SLOW_FROM);
    s_auto_lx = (int16_t)(sx * scale);
    s_auto_ly = (int16_t)(sy * scale);
    s_auto_live = 1;
    if (now >= next_say) {
        next_say = now + 1.0;
        recomp_log("[AUTO] t=%.1f at (%.1f %.1f %.1f) -> (%.0f, %.0f) %.0f units, stick (%d, %d)\n",
                now, chf[CHR_POSITION / 4], chf[CHR_POSITION / 4 + 1], chf[CHR_POSITION / 4 + 2], s_auto[cur].x, s_auto[cur].z,
                dist, s_auto_lx, s_auto_ly);
    }
}
/* The test hooks' part of each pad read (port/pad.c's pad_read). At the
 * first read: the press script and the autopilot's waypoints. At each:
 * JSRF_TRACE_AT's traces, then, on port 0 while a script or the autopilot
 * is set, the pad they make, in place of the host's. */
void pad_test_start(void)
{
    pad_script_load();
    if (s_auto_n < 0) auto_load();
}
int pad_test_inputs(uint32_t port, XBOX_INPUT_STATE *st)
{
    static uint32_t packet;
    trace_at_step();
    if (port == 0 && (s_pad_script_n > 0 || s_auto_n > 0)) {
        double now = pad_now();
        for (int i = 0; i < s_pad_script_n; i++)
            if (now >= s_pad_script[i].t && now < s_pad_script[i].t + s_pad_script[i].dur) {
                st->Gamepad.wButtons |= s_pad_script[i].buttons;
                if (s_pad_script[i].has_axis) {
                    if (s_pad_script[i].axis[0]) st->Gamepad.sThumbLX = s_pad_script[i].axis[0];
                    if (s_pad_script[i].axis[1]) st->Gamepad.sThumbLY = s_pad_script[i].axis[1];
                    if (s_pad_script[i].axis[2]) st->Gamepad.sThumbRX = s_pad_script[i].axis[2];
                    if (s_pad_script[i].axis[3]) st->Gamepad.sThumbRY = s_pad_script[i].axis[3];
                }
                for (int k = 0; k < 8; k++) if (s_pad_script[i].analog[k]) st->Gamepad.bAnalogButtons[k] = s_pad_script[i].analog[k];
                /* A scheduled press that is never polled looks exactly like
                 * a press the title ignored, and the two want completely
                 * different fixes. Say which one happened, once per entry. */
                if (!s_pad_script[i].said) {
                    s_pad_script[i].said = 1;
                    recomp_log("[PAD] %s delivered at %.1fs\n",
                            s_pad_script[i].name, now);
                }
            }
        if (s_auto_live) { st->Gamepad.sThumbLX = s_auto_lx; st->Gamepad.sThumbLY = s_auto_ly; }
        /* JSRF_TALK_AUTO_A=<t> (t > 1): stop at t seconds. The camera mode
         * it keys on is only updated while the follow camera runs, so after
         * a cut to an event it can stay 12 and skip the event's lines. */
        if (s_talk_auto_a < 0) {
            const char *v = sw_text(SW_JSRF_TALK_AUTO_A);
            s_talk_auto_a = v != NULL;
            s_talk_auto_a_until = (v && atof(v) > 1.0) ? atof(v) : TALK_AUTO_A_NEVER;
        }
        if (s_talk_auto_a && now < s_talk_auto_a_until && s_cam_mode_now == CAM_MODE_TALK
         && fmod(now, TALK_AUTO_A_EVERY) < TALK_AUTO_A_HOLD)
            st->Gamepad.bAnalogButtons[XBOX_BUTTON_A] = UINT8_MAX;
        for (int i = 0; i < s_auto_n && i < AUTO_WAYPOINTS; i++) {
            double dt = now - s_auto[i].t_done;
            const char *b = s_auto[i].btn;
            if (s_auto[i].state != 2 || !b[0] || dt < 0) continue;
            if (!((dt < AUTO_PRESS_HOLD)
               || (dt >= AUTO_PRESS_EVERY && dt < AUTO_PRESS_EVERY + AUTO_PRESS_HOLD)
               || (dt >= 2 * AUTO_PRESS_EVERY && dt < 2 * AUTO_PRESS_EVERY + AUTO_PRESS_HOLD))) continue;
            if (!strcmp(b, "A")) st->Gamepad.bAnalogButtons[XBOX_BUTTON_A] = UINT8_MAX;
            else if (!strcmp(b, "B")) st->Gamepad.bAnalogButtons[XBOX_BUTTON_B] = UINT8_MAX;
            else if (!strcmp(b, "X")) st->Gamepad.bAnalogButtons[XBOX_BUTTON_X] = UINT8_MAX;
            else if (!strcmp(b, "Y")) st->Gamepad.bAnalogButtons[XBOX_BUTTON_Y] = UINT8_MAX;
            else if (!strcmp(b, "LT")) st->Gamepad.bAnalogButtons[XBOX_BUTTON_LTRIGGER] = UINT8_MAX;
            else if (!strcmp(b, "RT")) st->Gamepad.bAnalogButtons[XBOX_BUTTON_RTRIGGER] = UINT8_MAX;
            else if (!strcmp(b, "START")) st->Gamepad.wButtons |= XBOX_GAMEPAD_START;
            { static int said[AUTO_WAYPOINTS]; int n = dt < AUTO_PRESS_HOLD ? 0 : dt < AUTO_PRESS_EVERY + AUTO_PRESS_HOLD ? 1 : 2;
              if (!(said[i] & (1 << n))) { said[i] |= 1 << n;
                recomp_log("[AUTO] t=%.1f arrival press %s (%d of 3) for waypoint %d\n", now, b, n + 1, i); } }
        }
        st->dwPacketNumber = ++packet;
        return 1;
    }
    return 0;
}

/* The XDK's pad API, answered by port/pad.c. */
/* XGetDevices(type) */
void sub_001BD5FF(void)
{
    g_eax = pad_get_devices((uint8_t *)g_xbox_mem_offset, GARG(1));
    g_esp += 4 + 4;
}
/* XGetDeviceChanges(type, &ins, &rem): pad.c says why it reports no change. */
void sub_001BD621(void)
{
    g_eax = pad_get_device_changes((uint8_t *)g_xbox_mem_offset, GARG(1), GARG(2), GARG(3));
    g_esp += 4 + 12;
}
/* XInputOpen(type, port, slot, polling) */
void sub_001C3BA1(void)
{
    g_eax = pad_open(GARG(1), GARG(2));
    g_esp += 4 + 16;
}
/* XInputClose(h) */
void sub_001C3C16(void)
{
    g_esp += 4 + 4;
}
/* XInputGetCapabilities(h, caps) */
void sub_001C3C22(void)
{
    g_eax = pad_get_capabilities((uint8_t *)g_xbox_mem_offset, GARG(1), GARG(2));
    g_esp += 4 + 8;
}
/* XInputGetState(h, state) */
void sub_001C3E14(void)
{
    g_eax = pad_get_state((uint8_t *)g_xbox_mem_offset, GARG(1), GARG(2));
    g_esp += 4 + 8;
}
/* XInputSetState(h, feedback): pad.c says where the motors' speeds are. */
void sub_001C3E85(void)
{
    g_eax = pad_set_state((uint8_t *)g_xbox_mem_offset, GARG(1), GARG(2));
    g_esp += 4 + 8;
}
/* XInputPoll(h) */
void sub_001C3EBD(void)
{
    g_eax = 0; g_esp += 4 + 4;
}

/* ---- the keys' way, at the player manager's update (port/keyboard_move.c)
 * sub_000A76E0 is the player manager's update (class DRV_CLASS, its
 * vtable's second entry). In its pad case (0x000A7940 to 0x000A7B16) it
 * reads the left stick's angle from the pad driver's table (PAD_TABLE, an
 * entry for each port and one for the main pad, which PAD_ENTRY_OF names for
 * each of the manager's pads), and turns it into the way the skater goes,
 * from the camera's heading (CAM_HEADING): within 60 degrees of straight up
 * it squares the angle (0x000A7ABF: a soft centre), and while the camera
 * keeps an old heading (CAM_HOLDS, after it changed mode) it goes the way it
 * had. Its camera is the one that follows its skater, found by its id
 * (sub_000128C0); the camera update has it (s_keys_cam). Those two reads,
 * at 0x000A79BD and 0x000A7A9C, are the only ones of the entry's angle.
 *
 * With Keyboard moves at Skater, the keys' stick (kbmove_pad, at the pad
 * read) pointed the skater's way from the camera's look, which the soft
 * centre then pulled towards the camera's heading each frame: W held while
 * the camera swung round turned the skater with it. Here the angle the
 * update reads is the one that sends the skater the keys' way, worked out
 * from the camera's heading and the skater's turn as the update finds them
 * (kbmove_angle), and the pad's own is put back after. The game's code is
 * right for a stick, and the pad driver's angle is the stick's: it is the
 * keys' way that the stick can't say exactly, so it is put in where the
 * game reads it, not made up for in the device model or the pad driver.
 *
 * The pad driver is a task of its own: it may write the entry while the
 * update runs. Then the update reads the pad's angle, the keys' stick, for
 * that frame, as before; and the pad's angle is put back only if the entry
 * still holds this one. */
#define PAD_ENTRY_OF       0x00215770u /* a manager's pad (DRV_PAD, 0 to DRV_MAIN_PAD): its entry in PAD_TABLE, a word each */
#define KEYS_CAM_FRESH_S   0.1         /* a camera not updated for this long is not the one the update uses */

extern void sub_000A76E0_gen(void);
void sub_000A76E0(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t drv = g_ecx, pad = DRV_NO_PAD, entry, cam, who, angle = 0, *at = NULL;
    uint32_t mine = 0, theirs = 0;
    int port = -1;
    if (xbox_guest_span(drv, DRV_READ) && *(const uint32_t *)(m + drv) == DRV_CLASS) {
        pad = *(const uint32_t *)(m + drv + DRV_PAD);
        port = kbmove_game_port(pad, *(const uint32_t *)(m + GAME_MAIN_PORT));
    }
    if (port >= 0 && s_keys_cam[port].drv == drv && pad_now() - s_keys_cam[port].at < KEYS_CAM_FRESH_S) {
        cam = s_keys_cam[port].cam;
        who = s_keys_cam[port].who;
        entry = *(const uint32_t *)(m + PAD_ENTRY_OF + pad * 4u);
        /* The camera still follows the skater this manager moves, by the pad. */
        if (entry < PAD_ENTRIES && xbox_guest_span(cam, CAM_READ)
            && xbox_guest_span(who, CHR_READ)
            && *(const uint32_t *)(m + cam + CAM_FOLLOWS) == who
            && *(const uint32_t *)(m + who + CHR_DRIVER) == drv && cam_pad_steered(m, cam, 0)
            && kbmove_angle((unsigned)port, *(const uint32_t *)(m + who + CHR_TURN),
                            *(const uint32_t *)(m + cam + CAM_HEADING),
                            *(const uint32_t *)(m + cam + CAM_HOLDS) != 0,
                            *(const uint32_t *)(m + cam + CAM_HELD_HEADING), &angle)) {
            at = (uint32_t *)(uintptr_t)(m + PAD_TABLE + entry * PAD_ENTRY_SIZE + PAD_ANGLE);
            theirs = __atomic_load_n(at, __ATOMIC_RELAXED);
            mine = angle;
            __atomic_store_n(at, mine, __ATOMIC_RELAXED);
        }
    }
    g_ecx = drv;
    sub_000A76E0_gen();
    if (at)
        __atomic_compare_exchange_n(at, &mine, theirs, 0, __ATOMIC_RELAXED, __ATOMIC_RELAXED);
}

