/* The camera: the game's camera, the follow camera's walls and the free
 * camera, the sun's glare behind walls (known bug 86), the camera call
 * counters, the draw distance, the free camera's and photo mode's eye in no
 * area, with photo mode's world held, and your own skater not drawn whole
 * (known bug 61), with the map's shadows, the backdrop and the Misc group's
 * draws. Moved from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "sun_flare.h"
#include "draw_distance.h"
#include "freecam.h"
#include "camera_walls.h"
#include "camera_scenes.h"
#include "keyboard_move.h"
#include "photo_mode.h"
#include "playback.h"
#include "pad.h"

/* ---- the camera -------------------------------------------------------------
 * Object 0x4C (class 0x1CD518) is the camera; sub_000A5070 its per-frame
 * update. It picks a mode from its target character's state (+0xE58, with
 * overrides from +0xF18, +0xEC8, +0xE38/+0xE3C), switches mode through the
 * table at 0x215534 when that changes (+0x208 holds the current one), runs
 * the mode's update from 0x215570, and returns early while +0x1E0 is set.
 * Eye at +0x44, target at +0x5C. JSRF_CAM_LOG=1 prints every change of the
 * mode inputs and the eye position once a second. */

/* What the free camera's hooks below use: the camera's fields, the fields of
 * the character it follows, the modes, and the follow camera's wall test as
 * sub_000A5B60 makes it. */
#define CAM_040            0x040u      /* words the camera log shows, whose meaning isn't known */
#define CAM_098            0x098u
#define CAM_1DC            0x1DCu
#define CAM_1E0            0x1E0u
#define CHR_F18            0xF18u      /* a character's word the camera log shows, whose meaning isn't known */
#define CAM_WALL_ARG       0x0BCu      /* what the wall test takes first */
#define CAM_SMOOTH_EYE     0x1E4u      /* the smoothed eye */
#define CAM_MODE           0x208u      /* the mode it is in */
#define CAM_EYE            0x20Cu      /* the working eye: the smoothed one, lifted */
#define CAM_TARGET         0x218u      /* the working target */
#define CHR_GRAFFITI_ON    0xE38u      /* the graffiti camera's other half: both make mode 13 (0xA50DF) */
#define CHR_GRAFFITI_CAM   0xE3Cu      /* the graffiti camera, asked for (sub_0008D280) */
#define CHR_FIXED_SHOT     0xEC8u      /* a fixed shot asked for: mode 10 (0xA50D0) */
#define CHR_FIXED_KIND     0xECCu      /* its kind: 0 an eye at a point, 1 one along a path, ... (sub_000A4640) */
#define CHR_EXIT_SHOT      0xF04u      /* the level exit's camera point set (sub_000A76E0, 0xA78F7) */
#define CHR_CAM_MODE       0xE58u      /* the mode it asks the camera for */
#define CHR_CAM_BEHIND     0xE5Cu      /* the camera back behind it, asked for */
#define CAM_MODE_FOLLOW    3u          /* follow: what a look goes back to (0x8B2CF) */
#define CAM_MODE_LOOK      9u          /* look at whoever the player talks to */
#define CAM_WORLD          0x0022FCE8u /* the collision world, the wall test's this */
#define CAM_WALL_MASK      0x33B7u     /* what the wall test stops at */
#define CAM_WALL_ANY       0xFFFFFFFFu /* its last argument, as sub_000A5B60 passes it */
#define CAM_WALL_LINE_RET  0x000A602Au /* where sub_000A5B60's line test returns to */
#define CAM_WALL_NEAR_RET  0x000A604Cu /* where its nearest-hit call returns to */
#define CAM_WALL_LOCALS    0x50u       /* sub_000A5B60's locals: the test's scratch */
#define CAM_WALL_HITS      0x40u       /* the hit record in them */
#define CAM_WALL_POINT_1   0x2Cu       /* the point in a hit from the record's first list */
#define CAM_WALL_POINT_2   0x50u       /* and from its second */
#define CAM_WALL_ENDS      0x18u       /* a line's two ends, kept past those locals */
#define CAM_SKATER_WHOLE   0x001C4BA4u /* the game's 15.0: a skater whose camera's eye is nearer is faded (sub_00081860) */
#define CAM_SKATER_HIDDEN  0x001CC624u /* the game's 3.0: nearer than this, it isn't drawn at all */
#define CAM_SKATER_FADE    0x001CD098u /* the game's 1/12: the fade a unit, from CAM_SKATER_HIDDEN out */
#define CAM_ID             0x008u      /* what the frame's camera is known by (GAME_FRAME_CAM) */
#define CAM_DISTANCE       0x230u      /* the eye's distance from the target (sub_000A28B0) */
#define VIEW_TALL          0.75        /* the frame's height over the width that angle spans */
#define DRV_MAIN_PAD       4u          /* the pad the game was started with: the main player's */
#define DRV_CONTROL        0x8B4u      /* what moves its skater (sub_000A76E0) */
#define DRV_PAD_PLAYS      0u          /* the pad moves it */
#define DRV_PAD_RECORDED   2u          /* the pad moves it, and the run is recorded */
#define DRV_PLAYBACK       1u          /* a recorded run moves it */
#define CAM_HEADING_RET    0x000A2937u /* where sub_000A28B0's call of the game's heading (sub_0004A7A0) returns */

/* Whether the camera follows a skater the pad moves, which the free camera
 * steers. Every skater with a pad builds a camera that follows it
 * (sub_00084200), and a scene that follows another skater around (Beat round
 * Dogenzaka Hill, Combo showing his line) is shown through that skater's own.
 * What moves a skater is its player manager's control state: the manager
 * reads the pad in states 0 and 2 only (sub_000A76E0, its table at 0xA8298);
 * 1 plays back a recorded run and 3 to 13 are scripted, and none of those
 * sees the L trigger either. The game's own test for the player's skater is
 * the same (sub_0004EBC0). say: log each camera's answer when it changes. */
int cam_pad_steered(const uint8_t *m, uint32_t cam, int say)
{
    static struct { uint32_t cam, ctl, pad; int ok; } said[4];
    static int next_slot;
    uint32_t who = *(const uint32_t *)(m + cam + CAM_FOLLOWS), drv = 0, ctl = 0, pad = DRV_NO_PAD;
    int ok = 0, i;
    if (xbox_guest_span(who, CHR_READ))
        drv = *(const uint32_t *)(m + who + CHR_DRIVER);
    if (xbox_guest_span(drv, DRV_READ) && *(const uint32_t *)(m + drv) == DRV_CLASS) {
        pad = *(const uint32_t *)(m + drv + DRV_PAD);
        ctl = *(const uint32_t *)(m + drv + DRV_CONTROL);
        ok = pad != DRV_NO_PAD && (ctl == DRV_PAD_PLAYS || ctl == DRV_PAD_RECORDED);
    } else
        drv = 0;
    if (!say) return ok;
    for (i = 0; i < 4 && said[i].cam != cam; i++) {}
    if (i < 4 && said[i].ok == ok && said[i].ctl == ctl && said[i].pad == pad) return ok;
    if (i == 4) { i = next_slot; next_slot = (next_slot + 1) % 4; }
    said[i].cam = cam; said[i].ok = ok; said[i].ctl = ctl; said[i].pad = pad;
    if (ok)
        recomp_log("[FREECAM] t=%.2f camera %08X: its skater is moved by the pad (port %d, control %u); the free camera's\n",
                pad_now(), cam, (int)pad, ctl);
    else if (!drv)
        recomp_log("[FREECAM] t=%.2f camera %08X: it follows %08X, which no player manager moves; the game's camera\n",
                pad_now(), cam, who);
    else
        recomp_log("[FREECAM] t=%.2f camera %08X: its skater is moved by %s, not a pad (control %u, pad %d); the game's camera\n",
                pad_now(), cam, pad == DRV_NO_PAD && (ctl == DRV_PAD_PLAYS || ctl == DRV_PAD_RECORDED)
                ? "nothing" : ctl == DRV_PLAYBACK ? "a recording" : "a script", ctl, (int)pad);
    return ok;
}

/* Half pipe cam unticked (camscene_rise): the camera whose update last
 * read the half pipe's jump as not asked for this frame, for its
 * post-update (sub_000A6100), which the task manager's second walk runs
 * after; 0: none. */
static uint32_t s_rise_cam;

struct KeysCamera s_keys_cam[4];

/* Input > Behaviour > Camera's log (port/camera_scenes.c): on a camera the
 * pad steers, each of the game's shots the ticks read as it starts, and
 * whether it plays, and the level exit's shot, which no tick touches; once
 * each time one starts, for each camera. kind: the fixed shot's (+0xECC). */
static void camscene_log(uint32_t cam, unsigned shots, unsigned hidden, int exit_shot,
                         uint32_t kind)
{
    static struct { uint32_t cam; unsigned shots; int exit_shot; } said[4];
    static int next_slot;
    static const char *const what[CAMSCENES] = {     /* CAMSCENE_ */
        "the graffiti shot (Graffiti cam)", "the half pipe's shot (Half pipe cam)",
        "a fixed shot of the stage's (Loop cam)" };
    unsigned started;
    int i;
    for (i = 0; i < 4 && said[i].cam != cam; i++) {}
    if (i == 4) {
        i = next_slot++ % 4;
        said[i].cam = cam;
        said[i].shots = 0;
        said[i].exit_shot = 0;
    }
    started = shots & ~said[i].shots;
    if (exit_shot && !said[i].exit_shot)
        recomp_log("[CAMSCENE] t=%.2f camera %08X: the level exit's shot, as the game has it (no tick's)\n",
                pad_now(), cam);
    for (int k = 0; k < CAMSCENES; k++)
        if (started & CAMSCENE_BIT(k)) {
            char how[24] = "";
            if (k == CAMSCENE_FIXED) snprintf(how, sizeof how, ", kind %u", kind);
            recomp_log("[CAMSCENE] t=%.2f camera %08X: %s%s, %s\n", pad_now(), cam, what[k], how,
                    hidden & CAMSCENE_BIT(k) ? "not played: its tick is off, so the camera follows"
                                             : "played as the game frames it");
        }
    said[i].shots = shots;
    said[i].exit_shot = exit_shot;
}

extern void sub_000A5070_gen(void);
void sub_000A5070(void)
{
    const int on = sw_given(SW_JSRF_CAM_LOG);
    static uint32_t last[10];
    static double next;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t cam = g_ecx, sprayed = 0, fixed = 0;
    uint32_t *gcam = NULL, *look = NULL, *hpipe = NULL, *fshot = NULL;
    if (s_rise_cam == cam) s_rise_cam = 0;
    /* The camera's mode is chosen here (0xA50BB) from what the skater asks
     * for: the mode it asks for (+0xE58), unless a fixed shot is asked for
     * (+0xEC8: mode 10) or the graffiti camera (+0xE38 and +0xE3C: mode 13).
     *
     * Input > Behaviour > Camera (port/camera_scenes.c) ticks three of the
     * game's own shots; one whose tick is off is read as not asked for, and
     * the camera follows the skater as anywhere else:
     *
     * - Graffiti cam: mode 13, which frames the spot and snaps back behind
     *   the player after. The spray code (sub_0008D280) asks for it with
     *   +0xE3C, and this update reads 0 in its place.
     * - Half pipe cam: mode 6, which the half pipe's jump asks for
     *   (sub_000996A0) as the mode it asks for. This update reads 3, follow,
     *   in its place.
     * - Loop cam: mode 10 for a fixed shot of the stage's, which the
     *   skater's update asks for in the stage's camera areas, a loop's or
     *   any other, while the level exit's camera point (+0xF04) is not set
     *   (0x80F72). This update reads 0 in place of +0xEC8. The level exit's
     *   own shot is mode 10 too, which the skater's update asks for once
     *   the player manager has set that point (0x8085B, sub_000A76E0): no
     *   tick touches it (camscene_asked).
     *
     * And while the free camera (port/freecam.c) is on, the camera never
     * turns to whoever the player talks to. Talking is mode 9, the look: the
     * talk button, or someone nearby who asks for it, sets the mode the
     * player asks for (+0xE58) to 9 (0x8B32A, 0x8B2A5), and switching to it
     * (sub_000A5A00) puts the target 33 units ahead, toward them, and the
     * eye 66 away. This update reads 3 in its place: the follow mode a look
     * goes back to when it ends (0x8B2CF). Coming to it from 9, when freecam
     * is turned on during a look, moves neither eye nor target
     * (sub_000A4BD0), as the end of a look doesn't.
     *
     * Nothing this update calls reads or writes any of these again (the
     * skater's own code does, outside it, and ends a look once +0xE58 is no
     * longer 9, a half pipe's jump once it lands, and a fixed shot once it
     * leaves its area), so each is put back after. Only on the camera of a
     * skater the pad moves (cam_pad_steered): a scene's shot, or its look at
     * someone, stays the game's. */
    if (xbox_guest_span(cam, CAM_READ) && cam_pad_steered(m, cam, 0)) {
        uint32_t who = ((const uint32_t *)(m + cam))[CAM_FOLLOWS / 4];
        if (xbox_guest_span(who, CHR_READ)) {
            uint32_t *chr = (uint32_t *)(uintptr_t)(m + who);
            unsigned shots = camscene_asked(chr[CHR_CAM_MODE / 4], chr[CHR_FIXED_SHOT / 4],
                                            chr[CHR_EXIT_SHOT / 4],
                                            chr[CHR_GRAFFITI_ON / 4] && chr[CHR_GRAFFITI_CAM / 4]);
            unsigned ticks = camscene_ticks(), hidden;
            /* A recording's ticks in place of the player's while it plays
             * (port/playback.c), or one's made before the ticks. */
            playback_camscenes(&ticks);
            if (ticks == PLAYBACK_CAMSCENES_BEFORE) ticks = camscene_ticks_before(freecam_on());
            hidden = camscene_hidden(shots, ticks);
            camscene_log(cam, shots, hidden, chr[CHR_FIXED_SHOT / 4] && chr[CHR_EXIT_SHOT / 4],
                         chr[CHR_FIXED_KIND / 4]);
            /* The free camera keeps its view as a shot that plays starts,
             * and eases back to it after (port/freecam.h). */
            freecam_shot(cam, (shots & ~hidden) != 0);
            if (hidden & CAMSCENE_BIT(CAMSCENE_GRAFFITI)) {
                gcam = &chr[CHR_GRAFFITI_CAM / 4];
                sprayed = *gcam;
                *gcam = 0;
            }
            if (hidden & CAMSCENE_BIT(CAMSCENE_HALF_PIPE)) {
                hpipe = &chr[CHR_CAM_MODE / 4];
                *hpipe = CAMSCENE_MODE_FOLLOW;
            }
            if (hpipe) s_rise_cam = cam;
            if (hidden & CAMSCENE_BIT(CAMSCENE_FIXED)) {
                fshot = &chr[CHR_FIXED_SHOT / 4];
                fixed = *fshot;
                *fshot = 0;
            }
            if (freecam_on() && chr[CHR_CAM_MODE / 4] == CAM_MODE_LOOK) {
                look = &chr[CHR_CAM_MODE / 4];
                *look = CAM_MODE_FOLLOW;
            }
        }
    }
    { static int looked;
      if (look && !looked)
          recomp_log("[FREECAM] t=%.2f talking: no look-at camera while freecam is on\n", pad_now());
      looked = look != NULL; }
    sub_000A5070_gen();
    if (gcam) *gcam = sprayed;
    if (hpipe) *hpipe = CAMSCENE_MODE_HALF_PIPE;
    if (fshot) *fshot = fixed;
    if (look) *look = CAM_MODE_LOOK;
    /* Keyboard moves (port/keyboard_move.c): the camera's look on the ground
     * and the skater's turn, for the pad's port, which the keys steer by. The
     * main player's manager names DRV_MAIN_PAD, not a port: its port is the
     * game's GAME_MAIN_PORT. And the manager, the camera and the skater, for
     * the manager's update (sub_000A76E0, below). The main player's skater,
     * and the camera's mode, for input playback's checks and idle moments
     * (port/playback.c). */
    if (xbox_guest_span(cam, CAM_READ) && cam_pad_steered(m, cam, 0)) {
        const float *cf = (const float *)(m + cam);
        uint32_t who = ((const uint32_t *)(m + cam))[CAM_FOLLOWS / 4];
        uint32_t drv = *(const uint32_t *)(m + who + CHR_DRIVER);
        int port = kbmove_game_port(*(const uint32_t *)(m + drv + DRV_PAD),
                                    *(const uint32_t *)(m + GAME_MAIN_PORT));
        if (port >= 0) {
            kbmove_view((unsigned)port,
                        cf[CAM_VIEW_TARGET / 4] - cf[CAM_VIEW_EYE / 4],           /* x */
                        cf[CAM_VIEW_TARGET / 4 + 2] - cf[CAM_VIEW_EYE / 4 + 2],   /* z */
                        *(const uint32_t *)(m + who + CHR_TURN));
            s_keys_cam[port].drv = drv;
            s_keys_cam[port].cam = cam;
            s_keys_cam[port].who = who;
            s_keys_cam[port].at = pad_now();
            if ((uint32_t)port == *(const uint32_t *)(m + GAME_MAIN_PORT)) {
                const float look[2] = { cf[CAM_VIEW_TARGET / 4] - cf[CAM_VIEW_EYE / 4],
                                        cf[CAM_VIEW_TARGET / 4 + 2] - cf[CAM_VIEW_EYE / 4 + 2] };
                const float eye[3] = { cf[CAM_VIEW_EYE / 4], cf[CAM_VIEW_EYE / 4 + 1], cf[CAM_VIEW_EYE / 4 + 2] };
                /* The skater's object, for the trace's fingerprint, where all
                 * of it is in guest memory. */
                const uint8_t *skater = xbox_guest_span(who, PLAYBACK_SKATER_BYTES) ? m + who : NULL;
                playback_view((float *)(uintptr_t)(m + who + CHR_POSITION),
                              (uint32_t *)(uintptr_t)(m + who + CHR_TURN),
                              ((const uint32_t *)(m + cam))[CAM_MODE / 4], look, eye, skater, game_random());
            }
        }
    }
    if (xbox_guest_span(cam, CAM_READ))
        s_cam_mode_now = ((const uint32_t *)(m + cam))[CAM_MODE / 4];
    { if (sw_given(SW_JSRF_CANS) && xbox_guest_span(cam, CAM_READ)) {
          uint32_t who = ((const uint32_t *)(m + cam))[CAM_FOLLOWS / 4];
          if (xbox_guest_span(who, CHR_READ))
              test_hooks_step((uint8_t *)(uintptr_t)(m + who));
      } }
    if (xbox_guest_span(cam, CAM_READ)) {
        uint32_t who = ((const uint32_t *)(m + cam))[CAM_FOLLOWS / 4];
        if (xbox_guest_span(who, CHR_READ)) {
            const float *chf = (const float *)(m + who);
            s_player_pos[0] = chf[CHR_POSITION / 4]; s_player_pos[1] = chf[CHR_POSITION / 4 + 1];
            s_player_pos[2] = chf[CHR_POSITION / 4 + 2];
            s_player_va = who;
        }
    }
    save_menu_open_step();
    mission_at_step();
    wide_reapply_step();
    if (xbox_guest_span(cam, CAM_READ)) {
        uint32_t who = ((const uint32_t *)(m + cam))[CAM_FOLLOWS / 4];
        if (xbox_guest_span(who, CHR_READ)) {
            /* The teleport no longer needs an autopilot to be set as well:
             * it was only ever called from inside that branch. */
            teleport_step((float *)(uintptr_t)(m + who));
            if (s_auto_n != 0)
                auto_step((const float *)(m + cam), (const float *)(m + who));
        }
    }
    if (!on || !xbox_guest_span(cam, CAM_READ)) return;
    {
        const uint32_t *c = (const uint32_t *)(m + cam);
        const float *cf = (const float *)(m + cam);
        uint32_t tgt = c[CAM_FOLLOWS / 4];
        uint32_t now[10];
        int i, changed = 0;
        now[0] = c[CAM_MODE / 4]; now[1] = c[CAM_1E0 / 4]; now[2] = c[CAM_040 / 4];
        now[3] = c[CAM_098 / 4];  now[4] = c[CAM_1DC / 4];
        now[5] = now[6] = now[7] = now[8] = now[9] = 0;
        if (xbox_guest_span(tgt, CHR_READ)) {
            const uint32_t *t = (const uint32_t *)(m + tgt);
            now[5] = t[CHR_CAM_MODE / 4]; now[6] = t[CHR_F18 / 4]; now[7] = t[CHR_FIXED_SHOT / 4];
            now[8] = t[CHR_GRAFFITI_ON / 4]; now[9] = t[CHR_GRAFFITI_CAM / 4];
        }
        for (i = 0; i < 10; i++) if (now[i] != last[i]) changed = 1;
        if (changed || jsrf_now() >= next) {
            next = jsrf_now() + 1.0;
            recomp_log("[CAM] t=%.2f flip %u cam %08X mode=%u +1E0=%u +40=%08X +98=%u +1DC=%u | char %08X E58=%u F18=%u EC8=%u E38=%u E3C=%u | eye (%.1f %.1f %.1f) tgt (%.1f %.1f %.1f)%s\n",
                    jsrf_now(), nv2a_gl_flips(), cam, now[0], now[1], now[2], now[3], now[4],
                    tgt, now[5], now[6], now[7], now[8], now[9],
                    cf[CAM_VIEW_EYE / 4], cf[CAM_VIEW_EYE / 4 + 1], cf[CAM_VIEW_EYE / 4 + 2],
                    cf[CAM_VIEW_TARGET / 4], cf[CAM_VIEW_TARGET / 4 + 1], cf[CAM_VIEW_TARGET / 4 + 2],
                    changed ? "  <- changed" : "");
            memcpy(last, now, sizeof last);
        }
    }
}

/* ---- the follow camera's walls, and the free camera (port/camera_walls.c,
 * port/freecam.c) -------------------------------------------------------
 * sub_000A6100 is the follow camera's post-update: the one the table at
 * 0x2155AC gives modes 3, 4, 5, 9 and 13, which jumps to sub_000A5B60. When
 * it returns, the working eye (+0x20C) is final for the frame; sub_000A28B0
 * then copies it to the camera's eye (+0x44) and takes the heading the
 * controls follow from it (+0x228). sub_000A5B60 works the working eye out
 * again each frame from its smoothed eye (+0x1E4), and nothing in the
 * follow modes reads it back: only that heading is kept, when a mode is
 * switched to (+0x234, sub_000A58E0 and the like) or the camera is put back
 * behind the player. freecam_orbit moves it around the working target
 * (+0x218), at the distance of the game's smoothed eye (+0x1E4), and the
 * game's own wall test runs again on it. The game's working eye is that
 * smoothed eye raised by the camera's lift (+0xE4, added at 0xA5F56), which
 * freecam leaves out (port/freecam.c says why). Only the camera of a skater
 * the pad moves is freecam's (cam_pad_steered): a scene shown through
 * another skater's camera stays the game's.
 *
 * sub_000A28B0 is the camera's post-update, which the task manager's second
 * walk runs (sub_00011D00) and its pause walks do not, though the update
 * walk may still run the camera's update. freecam_ran hears of each as it
 * ends, so a camera that was not post-updated keeps the free camera's view,
 * and one post-updated in a mode of the game's own starts it again. The
 * sound manager's update, which runs freecam_frame (sub_00116E30), comes
 * between the camera's update and its post-update: in a log of 22 November
 * 2026, with freecam_frame taking up the update's word on a shot
 * (freecam_shot), all 25 shots started the free camera again from the
 * game's view, the word "no shot" taken before the follow camera ran. So
 * the post-update takes it up, from the same frame. It also notes the view
 * it built (+0x44 and +0x5C, freecam_shown), for the free camera's glide
 * into the graffiti shot and out of the game's shots to start from: the
 * follow camera's hook moves the working eye and target for it, which
 * sub_000A5B60 works out again each frame, in every mode it runs, the
 * graffiti shot's too, from the smoothed ones (+0x1E4 and +0x1F0), so
 * nothing the game keeps from frame to frame changes.
 *
 * The L trigger (sub_00080340), and the player's set-up (sub_000836F0), ask
 * for the camera back behind the player: +0xE5C on the one it follows
 * (sub_00011BD0, +0x24). sub_000A5B60 does it -- its smoothed eye snaps
 * behind -- and clears the request; when it was cleared here, freecam starts
 * again from that eye.
 *
 * The wall test is sub_000A5B60's: a line against the world (sub_00018260)
 * and, when it is blocked, the nearest hit (sub_000194B0), which returns 1
 * when that hit is from the record's second list. The scratch is laid out as
 * that function's locals, with the result's pointer at +0, and the line's
 * ends past them; each call returns to where that function's own does.
 *
 * The game tests one line, from the target to the eye, and puts its eye on
 * the nearest hit: once its smoothed eye's move since the last frame crosses
 * a surface, and then each frame until the line is clear (+0xE0, 0xA5F88).
 * freecam's eye goes where the stick puts it, and it tests every frame. But
 * the view starts at the near plane, ahead of the eye, as wide as the
 * projection's angle: both are the camera device's, which the title sets
 * once, at start (DEV_NEAR, DEV_TAN_HALF; the angle spans 640 of the frame's
 * 480 lines, and widescreen widens it as wide_proj does). The camera's own
 * angle (+0x74) is not that one: it reads 0 in play, and only a scene's
 * camera sets it. So a surface that runs along the view -- a half pipe's
 * curve, a bump in the ground -- can cut into it while the line stays clear,
 * or meet it where the eye sits on the surface, as it does wherever the
 * eye's line meets a wall; widescreen widens the view, and so how far it
 * reaches across. camwall_clear (port/camera_walls.c) tests lines across the
 * view where it starts, and when a surface cuts across it, moves the eye
 * across, away from it, or else brings it in to where lines from the target
 * to the view's corners are clear. It keeps the eye from coming nearer the
 * player than where the view starts in front of them, nor from coming nearer
 * than the game draws the player whole (CAM_SKATER_WHOLE, the distance the
 * skaters' draw, sub_00081860, reads from the camera's +0x230 once
 * sub_000A28B0 has worked it out): nearer, the game fades your skater out,
 * and under CAM_SKATER_HIDDEN doesn't draw it. The free camera, turned toward
 * a wall by the player, would come that near; the game's own camera trails
 * the player and lifts when they drop, and comes that near where a wall
 * brings its view in. That hold is Input > Behaviour > Camera's No skater
 * fade (camwall_least), off by default, under Default cam fix, as the
 * game's own eye has it only while that is on; an eye the game itself put
 * nearer stays there. Off, either eye comes as near as its view allows. For
 * the free camera's eye it tests the eye's line first. The game's own eye, every
 * camera's but the one the free camera places, gets the same test of its
 * view, and of its line only where what the line meets hides the whole of
 * where the view starts: a half pipe's curve, or a wall that came between,
 * the eye behind it, which the game's own test misses, as it runs only when
 * the smoothed eye's move crosses a surface. A pole or a rail the game lets
 * pass between the player and the eye still passes, and the camera moves only
 * then or while a surface cuts across its view. It changes only the working
 * eye, so the game's smoothing and following go on as before. The graffiti
 * camera (mode 13) is the one mode it leaves be (camscene_shot,
 * port/camera_scenes.c): the game aims that shot at the spot being sprayed,
 * so the surface is right by the target, and the test would bring the eye
 * in to a first-person view.
 * And Default cam fix (camwall_on, its row in Input > Behaviour) turns it
 * off for the game's own eye altogether; the free camera's is kept out of
 * walls either way.
 * Each camera keeps its own state (camwall_for): split screen's players',
 * and a scene's shown through another skater's camera. This supplies the
 * line test, the game's own. */
extern void sub_00018260(void);
extern void sub_000194B0(void);
#define LINE_TEST_ARGS 6   /* sub_00018260's: the surfaces, the line's two ends, the hits, what it stops at, and any */
/* How much of the line from a to b is open, 0 to 1: up to the nearest hit. */
static double camwall_game_line(uint32_t cam, uint32_t scr, const double a[3], const double b[3])
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    float *ends = (float *)(m + scr + CAM_WALL_LOCALS);
    uint32_t args[LINE_TEST_ARGS], r, res;
    double len2 = 0, along = 0;
    int k;
    for (k = 0; k < 3; k++) { ends[k] = (float)a[k]; ends[3 + k] = (float)b[k]; }
    args[0] = cam + CAM_WALL_ARG; args[1] = scr + CAM_WALL_LOCALS;
    args[2] = scr + CAM_WALL_LOCALS + 3 * sizeof(float);
    args[3] = scr + CAM_WALL_HITS; args[4] = CAM_WALL_MASK; args[5] = CAM_WALL_ANY;
    g_ecx = CAM_WORLD;
    if (!guest_call_cdecl(sub_00018260, CAM_WALL_LINE_RET, LINE_TEST_ARGS, args)) return 1.0;
    *(uint32_t *)(m + scr) = 0;
    args[0] = scr + CAM_WALL_HITS; args[1] = scr;
    g_ecx = CAM_WORLD;
    r = guest_call_cdecl(sub_000194B0, CAM_WALL_NEAR_RET, 2, args);
    res = *(uint32_t *)(m + scr);
    if (!xbox_guest_span(res, CAM_WALL_POINT_2 + 3 * sizeof(float))) {
        static int once;
        if (res && !once++) recomp_log("[CAMWALL] wall test gave %08X; no wall test\n", res);
        return 1.0;
    }
    {
        const float *hit = (const float *)(m + res + (r ? CAM_WALL_POINT_2 : CAM_WALL_POINT_1));
        for (k = 0; k < 3; k++) {
            len2 += (b[k] - a[k]) * (b[k] - a[k]);
            along += (hit[k] - a[k]) * (b[k] - a[k]);
        }
    }
    if (!(len2 > 0)) return 1.0;
    along /= len2;
    return along < 0 ? 0 : along > 1 ? 1 : along;
}
/* What placed each camera's eye this frame, for the skaters' log
 * (skater_drawn_log) and the skaters' and the areas' draws while the free
 * camera places it (sub_0006AC10, sub_0006A970): the camera's post-update
 * (sub_000A28B0) notes the game's own mode first, and the follow camera's
 * hook below, which it runs, notes what it did; with the free camera, also
 * the eye the game had put there, before the free camera placed its own.
 * A camera the game doesn't post-update (paused) keeps what it last had. */
enum { EYE_SCENE, EYE_GAME, EYE_DCAMFIX, EYE_FREECAM };
static struct { uint32_t cam; int by; float game_eye[3]; } s_eye_by[CAMWALL_CAMERAS];
static void cam_eye_note(uint32_t cam, int by, const float game_eye[3])
{
    static unsigned next;
    unsigned i;
    for (i = 0; i < CAMWALL_CAMERAS && s_eye_by[i].cam != cam; i++) {}
    if (i == CAMWALL_CAMERAS) i = next++ % CAMWALL_CAMERAS;    /* the one noted longest ago */
    s_eye_by[i].cam = cam;
    s_eye_by[i].by = by;
    if (game_eye) memcpy(s_eye_by[i].game_eye, game_eye, sizeof s_eye_by[i].game_eye);
}
/* What placed camera cam's eye (EYE_), or -1 for a camera not seen; game_eye,
 * when not NULL, set to the eye the game put there, for EYE_FREECAM. */
static int cam_eye_placed(uint32_t cam, const float **game_eye)
{
    unsigned i;
    for (i = 0; i < CAMWALL_CAMERAS; i++)
        if (s_eye_by[i].cam == cam) {
            if (game_eye) *game_eye = s_eye_by[i].game_eye;
            return s_eye_by[i].by;
        }
    return -1;
}
static const char *cam_eye_by(uint32_t cam)
{
    static const char *const by_text[] = {                  /* EYE_ */
        "the game's camera, in a mode of its own", "the game's camera, as the game put it",
        "the game's camera, kept out of walls (Default cam fix)", "the free camera" };
    int by = cam_eye_placed(cam, NULL);
    return by < 0 ? "a camera not seen" : by_text[by];
}
/* camwall_clear's line test: the scratch on the guest stack, for this camera. */
struct camwall_line_at { uint32_t cam, scr; };
static double camwall_line(void *ctx, const double a[3], const double b[3])
{
    const struct camwall_line_at *at = (const struct camwall_line_at *)ctx;
    return camwall_game_line(at->cam, at->scr, a, b);
}
/* camwall_for's key for the free camera's eye: no mode's, so the game's own
 * eye and the free camera's never share a camera's state. */
#define CAM_WALLS_FREECAM 0xFFFFFFFFu
/* The eye of camera cam after walls, w its state: the free camera's
 * (freecam 1), whose own line is tested too, or the game's own, where the
 * game's wall test put it. */
static void camera_walls(uint32_t cam, struct camwall *w, int freecam)
{
    static const char *const by_text[] = {           /* camera_walls.h's CAMWALL_ */
        "with nothing in the way", "by the eye's line", "by a corner of the view",
        "by the eye's line (the corners have no room)", "for a corner of the view",
        "as near as it goes (the eye's line meets a wall by the player)" };
    /* CAMWALL_NEAREST with No skater fade on, whose floor is the game's. */
    static const char by_whole[] =
        "held where the game draws the player whole (the eye's line meets a wall nearer)";
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    float *cf = (float *)(m + cam);
    const float *tgt = cf + CAM_TARGET / 4;
    float *eye = cf + CAM_EYE / 4;
    uint32_t sv_ecx = g_ecx;
    struct camwall_line_at at;
    double u[3], need[3], push[3], d, half, ahead, hw, hh, least, open, eased;
    int k, by;
    /* The camera device, as the widescreen re-set checks it: not set yet,
     * the view's size is not known, and only the eye's line is tested. */
    if (!xbox_guest_span(s_cam_dev, DEV_TAN_HALF + sizeof(float))
     || *(const uint32_t *)(m + s_cam_dev) != DEV_CLASS)
        half = ahead = 0;
    else {
        half = *(const float *)(m + s_cam_dev + DEV_TAN_HALF);
        ahead = *(const float *)(m + s_cam_dev + DEV_NEAR);
    }
    for (k = 0; k < 3; k++) u[k] = eye[k] - tgt[k];
    d = sqrt(u[0] * u[0] + u[1] * u[1] + u[2] * u[2]);
    if (!(d > 0)) return;
    hw = ahead * half / (wide_proj() ? nv2a_wide_squeeze() : 1.0f);
    hh = ahead * half * VIEW_TALL;
    { static double said_w = -1, said_h = -1;
      if (hw != said_w || hh != said_h) {
          said_w = hw; said_h = hh;
          recomp_log("[CAMWALL] t=%.2f view: %.0f degrees across (4:3), starting %.2f ahead of the eye, %.2f by %.2f either side\n",
                  pad_now(), 2 * atan(half) * 180 / M_PI, ahead, hw, hh);
      } }
    if (!(hw >= 0 && hw < HUGE_VAL && hh >= 0 && hh < HUGE_VAL)) hw = hh = 0;
    /* The eye no nearer the player than the game draws them whole, with No
     * skater fade on (camwall_least): the game's own distance, which the
     * skaters' draw reads. Nearer, the game fades your skater out, and under
     * CAM_SKATER_HIDDEN doesn't draw it. The free camera's eye and the
     * game's alike, the game's only with Default cam fix on, as only then
     * does it come here (sub_000A6100). Off, either has the view's floor
     * alone, and the game fades the player where the eye comes that near, as
     * on the Xbox. */
    least = camwall_least(freecam, *(const float *)(m + CAM_SKATER_WHOLE));
    if (!RECOMP_CHECK(least >= 0 && least < HUGE_VAL, "the game's whole-draw distance reads %g", least))
        least = 0;
    g_esp -= CAM_WALL_LOCALS + CAM_WALL_ENDS;
    at.cam = cam;
    at.scr = g_esp;
    /* How far out it can be, and how far across there; then where it goes
     * this frame -- in at once, back out by degrees after a moment
     * (port/camera_walls.c) -- and, when that is short of it, its view there
     * tested too, with how far across it moves there; then how far across
     * this frame, the same way. */
    open = camwall_clear(tgt, eye, 1.0, freecam, least, ahead, hw, hh, camwall_line, &at, need,
                         &by);
    eased = camwall_share(w, open);
    if (eased < open) {
        double there = camwall_clear(tgt, eye, eased, freecam, least, ahead, hw, hh, camwall_line,
                                     &at, need, &by);
        if (there < eased) eased = camwall_share(w, there);
    }
    camwall_across(w, tgt, eye, eased, need, ahead, hw, hh, camwall_line, &at, push);
    g_ecx = sv_ecx;
    g_esp += CAM_WALL_LOCALS + CAM_WALL_ENDS;
    if (!(eased < 1) && push[0] == 0 && push[1] == 0 && push[2] == 0) return;
    for (k = 0; k < 3; k++) eye[k] = (float)(tgt[k] + u[k] * eased + push[k]);
    {
        static double next[2];
        if (pad_now() >= next[freecam]) {
            next[freecam] = pad_now() + 1.0;
            if (freecam)
                recomp_log("[FREECAM] t=%.2f wall: ", pad_now());
            else
                recomp_log("[CAMWALL] t=%.2f camera %08X mode %u: ", pad_now(), cam,
                        ((const uint32_t *)cf)[CAM_MODE / 4]);
            recomp_log("eye pulled in to %.0f%% of %.1f and %.1f across, %s, at (%.1f %.1f %.1f)\n",
                    eased * 100, d,
                    sqrt(push[0] * push[0] + push[1] * push[1] + push[2] * push[2]),
                    (eased < open || push[0] != need[0] || push[1] != need[1] || push[2] != need[2])
                        && by == CAMWALL_CLEAR ? "waiting or easing back out"
                    : by == CAMWALL_NEAREST && least > 0 ? by_whole : by_text[by],
                    eye[0], eye[1], eye[2]);
        }
    }
}
extern void sub_000A6100_gen(void);
void sub_000A6100(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t cam = g_ecx, who = 0, asked = 0, mode;
    float *cf, eye[3], game_eye[3], seye[3];
    int placed = FREECAM_OFF, behind, glided = 0;
    struct camwall *w;
    if (xbox_guest_span(cam, CAM_READ)) {
        who = *(uint32_t *)(m + cam + CAM_FOLLOWS);
        if (xbox_guest_span(who, CHR_READ)) asked = *(uint32_t *)(m + who + CHR_CAM_BEHIND);
    }
    sub_000A6100_gen();
    if (!xbox_guest_span(cam, CAM_READ)) return;
    cf = (float *)(m + cam);
    mode = ((const uint32_t *)cf)[CAM_MODE / 4];
    behind = asked && !*(uint32_t *)(m + who + CHR_CAM_BEHIND);
    if (mode != CAMSCENE_MODE_GRAFFITI && cam_pad_steered(m, cam, 0))
        photo_mode_followed(cam);                   /* the player has control */
    /* Half pipe cam unticked: through the half pipe's jump, the target and
     * the eye as much higher as the skater is, and the free camera's orbit
     * with them (port/camera_scenes.h). The heading the controls follow,
     * which sub_000A28B0 takes from them after, is the same. */
    memcpy(seye, cf + CAM_SMOOTH_EYE / 4, sizeof seye);
    if (xbox_guest_span(who, CHR_READ) && !camscene_shot(mode) && cam_pad_steered(m, cam, 0)) {
        static CAMSCENE_RISE rise;
        static uint32_t rise_cam;
        static int said;
        int jump = cam == s_rise_cam;
        double lift;
        if (cam != rise_cam) { memset(&rise, 0, sizeof rise); rise_cam = cam; }
        lift = camscene_rise(&rise, jump, *(const float *)(m + who + CHR_POSITION + 4),
                             cf[CAM_TARGET / 4 + 1]);
        if (jump != said) {
            said = jump;
            recomp_log("[CAMSCENE] t=%.2f camera %08X: %s\n", pad_now(), cam,
                    jump ? "the half pipe's jump, Half pipe cam off: the camera rises and falls with the skater"
                         : "the half pipe's jump over: letting go of the rise");
        }
        if (lift != 0) {
            cf[CAM_TARGET / 4 + 1] += (float)lift;
            cf[CAM_EYE / 4 + 1] += (float)lift;
            seye[1] += (float)lift;
        }
    }
    /* The graffiti shot is the game's to frame, whatever the free camera
     * (Graffiti cam, port/camera_scenes.c; unticked, the camera update never
     * switches to it on this camera): the free camera glides into it, and
     * out of it back to where the player had it (port/freecam.h). */
    if (cam_pad_steered(m, cam, 1) && !camscene_shot(mode))
        placed = freecam_orbit(cam, mode, cf + CAM_TARGET / 4, seye, behind, eye);
    if (placed != FREECAM_OFF) {
        w = camwall_for(cam, CAM_WALLS_FREECAM);
        if (placed == FREECAM_STARTED) camwall_reset(w);
        memcpy(game_eye, cf + CAM_EYE / 4, sizeof game_eye);  /* the game's, for the areas' draw */
        memcpy(cf + CAM_EYE / 4, eye, sizeof eye);
        camera_walls(cam, w, 1);
        /* Out of one of the game's shots, from its view to this one, after
         * walls: the shot's view is the game's, and what it looks at, the
         * graffiti shot's spot by a wall, would bring the eye in. */
        freecam_view(cam, 0, cf + CAM_EYE / 4, cf + CAM_TARGET / 4);
        cam_eye_note(cam, EYE_FREECAM, game_eye);
        return;
    }
    /* The game's own eye: its state goes with its mode, and starts again
     * when the game puts the camera back behind the player. With Default
     * cam fix off (camwall_on), the eye stands where the game put it, as on
     * the Xbox, and its state starts again, so turning it back on starts
     * from the game's eye. The graffiti shot is left as the game frames it
     * (camscene_shot); its state is still taken, so the follow mode after
     * it starts again, as before. Into it, the free camera glides from its
     * own view to the game's (port/freecam.h, freecam_view). */
    w = camwall_for(cam, mode);
    if (camscene_shot(mode) && cam_pad_steered(m, cam, 0)) {
        memcpy(game_eye, cf + CAM_EYE / 4, sizeof game_eye);
        if (freecam_view(cam, 1, cf + CAM_EYE / 4, cf + CAM_TARGET / 4)) glided = 1;
    }
    cam_eye_note(cam, glided ? EYE_FREECAM : EYE_GAME, glided ? game_eye : NULL);
    if (!camwall_on()) {
        camwall_reset(w);
        return;
    }
    if (behind) camwall_reset(w);
    if (camscene_shot(mode)) {
        static double next;
        if (pad_now() >= next) {
            next = pad_now() + 1.0;
            recomp_log("[CAMWALL] t=%.2f camera %08X mode %u: the graffiti shot, as the game frames it (no wall test)\n",
                    pad_now(), cam, mode);
        }
        return;
    }
    camera_walls(cam, w, 0);
    cam_eye_note(cam, EYE_DCAMFIX, NULL);
}

/* ---- the sun's glare behind walls (known bug 86, port/sun_flare.h) ---------
 *
 * sub_00044E80 is the sun flare's test, from its update's second slot
 * (sub_00046630, through sub_000464C0): 1 when something stands between the
 * camera's eye and the sun, and the glare gives way to the blocked sprite.
 * sub_00044C90 has cut the line from the eye to the sun's point into pieces
 * and, for each, kept the piece's box and asked the collision world for the
 * surfaces in it. This tests each piece that has any with the game's line
 * test, sub_00018260, as the follow camera's wall test does. It isn't fixed
 * where the pieces are made: the game's own test is the defect, testing each
 * piece from its box's smallest corner to its largest, so the recompiled code
 * matches its instructions, and no other function shows it.
 * The fix's result is steadied (sun_flare_steady), counted over the last
 * second: the glare hides only once nearly all of it was blocked, so a flip
 * for a frame or two at an edge doesn't start the game's fade.
 * With the fix off and its log off, the game's own test runs as it is. */
#define FLARE_STATE        0x048u      /* 1 in sight, 2 blocked, 4 going to blocked, 3 back, 0 off */
#define FLARE_EYE          0x050u      /* the camera's eye: where the line starts */
#define FLARE_SUN          0x084u      /* the sun's point: where it ends */
#define FLARE_PIECES       0x934u      /* how many pieces the line is cut into (sub_00044C90) */
#define FLARE_PIECE        0x13Cu      /* the first piece's record */
#define FLARE_PIECE_SIZE   0x44u       /* and each one's size */
#define PIECE_LO           0x08u       /* the piece's box: its smallest corner */
#define PIECE_HI           0x14u       /* and its largest */
#define PIECE_LIST         0x20u       /* the surfaces in it (sub_00016260): the line test's first argument */
#define PIECE_SURFS_1      0x24u       /* how many in its two parts: with none in either, */
#define PIECE_SURFS_2      0x34u       /* it isn't tested */
#define FLARE_LINE_MASK    0xFFFFu     /* what the flare's line test stops at */
#define FLARE_LINE_ANY     0xFFFFFFFFu /* its last argument, as sub_00044E80 passes it */
#define FLARE_LINE_RET     0x00044ECEu /* where sub_00044E80's line test returns to */
#define FLARE_HITS         0x00u       /* below the stack: the line test's hit record, */
#define FLARE_ENDS         0x10u       /* then the line's two ends, */
#define FLARE_SCRATCH      0x40u       /* in this much */
#define FLARE_HOLDS        4           /* flares held at once: a camera each, up to 4 in split screen */
extern void sub_00044E80_gen(void);
void sub_00044E80(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    const uint32_t flare = g_ecx;
    const int fix = sun_flare_fix_on(), log = sun_flare_log_on();
    static SunFlareHold hold[FLARE_HOLDS]; /* a flare each */
    static unsigned next;           /* the slot a flare not in it takes, the oldest */
    SunFlareTest test;
    uint32_t scr, args[LINE_TEST_ARGS];
    float *ends;
    int i, k;
    if (!fix && !log) {
        sub_00044E80_gen();
        return;
    }
    memset(&test, 0, sizeof test);
    test.t = pad_now();
    test.flare = flare;
    test.state = (int)*(uint32_t *)(m + flare + FLARE_STATE);
    test.pieces = (int)*(int32_t *)(m + flare + FLARE_PIECES);
    test.game = test.real = -1;
    test.fix = fix;
    for (k = 0; k < 3; k++) {
        test.eye[k] = *(float *)(m + flare + FLARE_EYE + 4 * k);
        test.dir[k] = *(float *)(m + flare + FLARE_SUN + 4 * k) - test.eye[k];
    }
    g_esp -= FLARE_SCRATCH;
    scr = g_esp;
    ends = (float *)(m + scr + FLARE_ENDS);
    for (i = 0; i < test.pieces && i < SUN_FLARE_PIECES; i++) {
        const uint32_t rec = flare + FLARE_PIECE + (uint32_t)i * FLARE_PIECE_SIZE;
        const float *lo = (const float *)(m + rec + PIECE_LO), *hi = (const float *)(m + rec + PIECE_HI);
        if (!*(uint32_t *)(m + rec + PIECE_SURFS_1) && !*(uint32_t *)(m + rec + PIECE_SURFS_2)) continue;
        test.tested++;
        args[0] = rec + PIECE_LIST;
        args[1] = scr + FLARE_ENDS;
        args[2] = scr + FLARE_ENDS + 3 * sizeof(float);
        args[3] = scr + FLARE_HITS;
        args[4] = FLARE_LINE_MASK;
        args[5] = FLARE_LINE_ANY;
        /* The game's line, from the box's smallest corner to its largest,
         * for the log; the fix on alone doesn't need it. */
        if (log && test.game < 0) {
            memcpy(ends, lo, 3 * sizeof(float));
            memcpy(ends + 3, hi, 3 * sizeof(float));
            g_ecx = CAM_WORLD;
            if (guest_call_cdecl(sub_00018260, FLARE_LINE_RET, LINE_TEST_ARGS, args)) test.game = i;
        }
        /* The real line, along the piece. */
        if (test.real < 0) {
            sun_flare_ends(lo, hi, test.dir, ends, ends + 3);
            g_ecx = CAM_WORLD;
            if (guest_call_cdecl(sub_00018260, FLARE_LINE_RET, LINE_TEST_ARGS, args)) test.real = i;
        }
        if (test.real >= 0 && (!log || test.game >= 0)) break;
    }
    g_esp += FLARE_SCRATCH;
    if (fix) {
        SunFlareHold *h = NULL;
        for (k = 0; k < FLARE_HOLDS && !h; k++)
            if (hold[k].flare == flare) h = &hold[k];
        if (!h) h = &hold[next++ % FLARE_HOLDS];
        test.shown = sun_flare_steady(h, flare, test.real >= 0);
    } else {
        test.shown = test.game >= 0;
    }
    if (log) sun_flare_note(&test);
    g_eax = (uint32_t)test.shown;
    g_esp += 4;         /* thiscall with nothing on the stack: its return */
}

/* sub_00044F00 gives the flare's two sprites their colours for this frame,
 * by its state and the sun's height: its first argument the glare's, the
 * second the sprite the game draws in its place while the sun is blocked
 * (+0xE8), each faded as the state changes (sub_00044BA0 counts the fade
 * down). With the fix on, the second is nothing, so no sprite shows over
 * what blocks the sun: its blend adds the colour, so nothing adds nothing.
 * Not at the source: the game draws that sprite on purpose; the fix leaves
 * it out. */
#define FLARE_BLOCKED_COLOUR 2      /* the argument with the blocked sprite's colour */
extern void sub_00044F00_gen(void);
void sub_00044F00(void)
{
    const uint32_t blocked = GARG(FLARE_BLOCKED_COLOUR);
    sub_00044F00_gen();
    if (sun_flare_fix_on() && blocked)
        *(uint32_t *)((uint8_t *)g_xbox_mem_offset + blocked) = 0;
}

/* ---- camera call counters (JSRF_CAM_LOG=1): which camera methods and mode
 * handlers actually run, printed every two seconds from the poser. */
#define CAM_COUNTED(X) X(000A28B0) X(000A2960) X(000A3A70) X(000A3BD0) X(000A3D10) X(000A59B0) \
                       X(000A58B0) X(000A58C0) X(000A58E0) X(000A3E50) X(000A4100) X(000A5A00) \
                       X(000A5A70) X(000A5AC0) X(000A5AF0) X(000A4890) X(000A4D80) X(000A4C30)
#define CAMCNT_INDEX(va) CAMCNT_##va,
#define CAMCNT_VA(va) 0x##va##u,
enum { CAM_COUNTED(CAMCNT_INDEX) CAMCNT_ALL };
static unsigned long jsrf_camcnt[CAMCNT_ALL];
static const uint32_t jsrf_camva[CAMCNT_ALL] = { CAM_COUNTED(CAMCNT_VA) };
/* A method only counted (one per line as well, for manual_scan). */
#define CAM_COUNT_WRAP(va) void sub_##va(void) { jsrf_camcnt[CAMCNT_##va]++; sub_##va##_gen(); }
/* The heading the controls follow while the free camera glides
 * (port/freecam.h, freecam_ahead): sub_000A28B0 takes it from the view the
 * frame shows, its working eye (+0x20C) and target (+0x218), as the game's
 * sub_0004A7A0 of the look's x and z; here the same, of the view the glide
 * is headed to. As the camera cuts to a shot and back (sub_000A5AF0,
 * sub_000A58E0), the game keeps the heading it had (CAM_HELD_HEADING) and,
 * while CAM_HOLDS is set, the player manager's pad case (sub_000A76E0,
 * 0x000A799E to 0x000A7A80) sends the skater the way it went; it lets go
 * when the stick is let go, 6 frames after it turns over 20 degrees from
 * where it pointed, or once the heading comes within 20 degrees of the kept
 * one (0x000A7A4D). A glide starts from the view the heading was kept from,
 * so that last let go on its first frame, and the stick then went by the
 * gliding view: the game's code is right for its own cuts, and the glide is
 * the free camera's, so the heading is put where the cut would put it. */
extern void sub_0004A7A0(void);
static void cam_heading_ahead(uint32_t cam, const float eye[3], const float tgt[3])
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    float look[2];
    uint32_t args[2];
    look[0] = tgt[0] - eye[0];
    look[1] = tgt[2] - eye[2];
    memcpy(args, look, sizeof args);
    *(uint32_t *)(m + cam + CAM_HEADING) = guest_call_cdecl(sub_0004A7A0, CAM_HEADING_RET, 2, args);
}

/* The game's hold of the skater's way (CAM_HOLDS), on a camera the free
 * camera steers, for the log: as it starts, and as it ends, in degrees. */
#define GAME_TURN 65536.0   /* the game's angles: 0x10000 a turn */
static void cam_hold_log(const uint8_t *m, uint32_t cam)
{
    static uint32_t said_cam;
    static int said;
    int holds;
    if (!freecam_on() || !cam_pad_steered(m, cam, 0)) return;
    holds = *(const uint32_t *)(m + cam + CAM_HOLDS) != 0;
    if (cam == said_cam && holds == said) return;
    if (holds)
        recomp_log("[FREECAM] t=%.2f camera %08X: the skater keeps its way (the game's hold, heading %.0f;"
                " the controls' heading %.0f)\n", pad_now(), cam,
                (int16_t)*(const uint32_t *)(m + cam + CAM_HELD_HEADING) * (360.0 / GAME_TURN),
                (int16_t)*(const uint32_t *)(m + cam + CAM_HEADING) * (360.0 / GAME_TURN));
    else if (cam == said_cam)
        recomp_log("[FREECAM] t=%.2f camera %08X: the game's hold let go; the controls follow heading %.0f\n",
                pad_now(), cam, (int16_t)*(const uint32_t *)(m + cam + CAM_HEADING) * (360.0 / GAME_TURN));
    said_cam = cam;
    said = holds;
}

extern void sub_000A28B0_gen(void);
void sub_000A28B0(void)
{
    uint32_t cam = g_ecx;
    jsrf_camcnt[CAMCNT_000A28B0]++;
    cam_eye_note(cam, EYE_SCENE, NULL);     /* the follow camera's hook, which this runs, says more */
    sub_000A28B0_gen();
    freecam_ran(cam);                       /* as it ends: what ran in it is known (port/freecam.h) */
    if (xbox_guest_span(cam, CAM_READ)) {
        const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
        const float *cf = (const float *)(m + cam);
        float eye[3], tgt[3];
        if (freecam_ahead(cam, eye, tgt)) cam_heading_ahead(cam, eye, tgt);
        cam_hold_log(m, cam);
        freecam_shown(cam, cf + CAM_VIEW_EYE / 4, cf + CAM_VIEW_TARGET / 4);   /* for a glide from it */
    }
}
/* The follow camera's draw: the camera it is, while it runs, for the set
 * of areas it makes from its eye (sub_0006A970), and whether photo mode
 * placed that eye (port/photo_mode.h): photo mode places the eye and the
 * look point the draw builds the view from first, while it holds the world
 * and this is its camera. */
static uint32_t s_cam_drawing;
static int s_photo_drawing;
extern void sub_000A2960_gen(void);
void sub_000A2960(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t was = s_cam_drawing, cam = g_ecx;
    int photo_was = s_photo_drawing;
    jsrf_camcnt[CAMCNT_000A2960]++;
    s_cam_drawing = cam;
    s_photo_drawing = 0;
    if (photo_mode_holding() && xbox_guest_span(cam, CAM_VIEW_TARGET + 3 * sizeof(float))) {
        float *cf = (float *)(m + cam);
        s_photo_drawing = photo_mode_place(cam, cf + CAM_VIEW_EYE / 4, cf + CAM_VIEW_TARGET / 4);
    }
    sub_000A2960_gen();
    s_cam_drawing = was;
    s_photo_drawing = photo_was;
    wide_haze_corners("sub_000A2960");
}
extern void sub_000A3A70_gen(void);
CAM_COUNT_WRAP(000A3A70)
extern void sub_000A3BD0_gen(void);
CAM_COUNT_WRAP(000A3BD0)
extern void sub_000A3D10_gen(void);
CAM_COUNT_WRAP(000A3D10)
extern void sub_000A59B0_gen(void);
CAM_COUNT_WRAP(000A59B0)
extern void sub_000A58B0_gen(void);
CAM_COUNT_WRAP(000A58B0)
extern void sub_000A58C0_gen(void);
CAM_COUNT_WRAP(000A58C0)
extern void sub_000A58E0_gen(void);
CAM_COUNT_WRAP(000A58E0)
extern void sub_000A3E50_gen(void);
CAM_COUNT_WRAP(000A3E50)
extern void sub_000A4100_gen(void);
CAM_COUNT_WRAP(000A4100)
extern void sub_000A5A00_gen(void);
CAM_COUNT_WRAP(000A5A00)
extern void sub_000A5A70_gen(void);
CAM_COUNT_WRAP(000A5A70)
extern void sub_000A5AC0_gen(void);
CAM_COUNT_WRAP(000A5AC0)
extern void sub_000A5AF0_gen(void);
CAM_COUNT_WRAP(000A5AF0)
extern void sub_000A4890_gen(void);
CAM_COUNT_WRAP(000A4890)
extern void sub_000A4D80_gen(void);
void sub_000A4D80(void) { jsrf_camcnt[CAMCNT_000A4D80]++; sub_000A4D80_gen(); wide_haze_corners("sub_000A4D80"); }
extern void sub_000A4C30_gen(void);
CAM_COUNT_WRAP(000A4C30)
#define CAMCNT_EVERY 2.0   /* seconds between the counts' lines */
void jsrf_cam_counts(void)
{
    const int on = sw_given(SW_JSRF_CAM_LOG); static double next;
    int i; char line[1024]; int len = 0;
    if (!on || jsrf_now() < next) return;
    next = jsrf_now() + CAMCNT_EVERY;
    len += snprintf(line + len, sizeof line - len, "[CAMCNT] t=%.1f", jsrf_now());
    for (i = 0; i < (int)(sizeof jsrf_camcnt / sizeof jsrf_camcnt[0]); i++)
        if (jsrf_camcnt[i])
            len += snprintf(line + len, sizeof line - len, " %05X:%lu", jsrf_camva[i], jsrf_camcnt[i]);
    recomp_log("%s\n", line);
}


/* ---- draw distance ------------------------------------------------------------
 * Display > Draw distance (port/draw_distance.c) draws the world's objects
 * further than the game does: 2x, 3x or 4x its own distances, or Unlimited,
 * up to the camera's far plane. The game decides whether to draw each object
 * in a few gates. Each moves the object's centre into view space with the
 * matrix on top of the stack (sub_001BAB20), compares its depth there with
 * distances of the game's own, before or after the device's on-screen test
 * (vtable 0x1E0F00 +0x9C), and fades it out over the last stretch
 * (draw-distance/SEARCH-FINDINGS.md has how each was found):
 *
 *   sub_000C29C0  a person in a crowd: drawn to 400, faded from 300 by its
 *                 caller sub_000C2FE0 (the person's draw); the crowd's two
 *                 updates, sub_000C39E0 and sub_000C3A20, move only the
 *                 people within the same 400
 *   sub_000435B0  the pickups (the spray cans): drawn to 500, faded from 450
 *   sub_0003BCD0  the race's checkpoints: drawn to 400, faded from 300
 *   sub_000B9B50  every prop and car set's object: near to 400, then faded
 *                 by its callers through sub_000B9C70 to 500, then not drawn
 *   sub_000C1340  the Enemy bank's kinds (police, tanks and the rest): three
 *                 distances each, as arguments, a < b < c: faded from b to c
 *   sub_000E3930, sub_000E3BB0  a part attached to one of those: shown to 600
 *
 * A step multiplies every distance an object is cut or faded at, so each
 * kind keeps its own in proportion; Unlimited sets them to the largest float,
 * which no depth reaches, so nothing is cut or faded, and the on-screen test
 * and the far plane are what is left. What only picks a model's detail and
 * hides nothing stays the game's: sub_000C1340's a, a crowd's 15 (nearer, the
 * person isn't drawn). So does what else hides an object -- its area not
 * being drawn, a mission not having made it -- which is not a distance.
 *
 * Nothing is wrong in these functions: their distances are the game's
 * design, and the lifted code reads them from the game's constants at run
 * time as the console's does, so the recompiler, the runtime and the device
 * models aren't involved. Drawing further is a change to the game's own
 * logic, made here. At 1x every override runs the game's body and nothing
 * else.
 *
 * Most gates run as they are, with their constants set to the step's for the
 * length of the call (draw_distance_with). The constants are shared -- the
 * 400.0 at 0x1CA43C is read by twelve functions, the 0.01 at 0x1CA434 by
 * dozens -- but nothing these gates call reads them: they call the
 * transform, fabs (sub_0014C7F0) and the on-screen test (sub_00153C50, which
 * reads only its planes), or nothing; sub_000E3930 and sub_000E3BB0 call more,
 * and none of the 73 functions they reach is another reader of their 600
 * (the calls through vtables, to models and the device, aren't followed by
 * that count). Three that call further are written again instead, at 2x and
 * up: the person's draw, whose fade is followed by the model's draw, which may
 * read the shared 0.01; and the crowd's two updates, which run each person's
 * update. Each override counts what it lets through for the [DRAW] line. */

#define DD_K400         0x1CA43Cu   /* 400.0: crowds', checkpoints' and props' */
#define DD_K300         0x1CA438u   /* 300.0: crowds' and checkpoints' fade start */
#define DD_K1_100       0x1CA434u   /* 0.01 = 1 / (400 - 300), and props' 1 / (500 - 400) */
#define DD_K500         0x1CA6C0u   /* 500.0: pickups' and props' */
#define DD_K450         0x1CA6BCu   /* 450.0: pickups' fade start */
#define DD_K1_50        0x1CA6B8u   /* 0.02 = 1 / (500 - 450) */
#define DD_K600         0x1CED60u   /* 600.0: the attached part's */
#define MATRIX_TOP      0x264C04u   /* -> the matrix stack's top, -> its matrix */
#define MATRIX_ORIGIN_Z 0x38u       /* the matrix's translation z: the origin's depth */

/* A crowd's person (vtables 0x1CDC60, 0x1CDCB0, 0x1CDCF8) and its group
 * (vtable 0x1CDD60, people in a list from +0x44). */
#define PERSON_MATRIX   0x04u       /* where it stands and faces */
#define PERSON_FLAGS    0x30u
#define PERSON_SHOWN    0x01u       /*   once it has been in range and on screen */
#define PERSON_HIDDEN   0x02u
#define PERSON_TURN     0x40u       /* its heading (0x10000 a turn) */
#define PERSON_DEPTH    0x48u       /* fabs(view z) at its last draw */
#define PERSON_STATE    0x4Cu       /* sub_000C29C0's answer at its last draw */
#define PERSON_MODEL    0x60u       /* its model's number in the People bank */
#define PERSON_LOOK     0x6Cu       /* handed to the model's +0x5C (not traced) */
#define PERSON_DRAW_A   0x7Cu       /* the model's draw's two arguments */
#define PERSON_DRAW_B   0x80u
#define PERSON_NEXT     0xC8u
#define PERSON_UPDATE_A 0x28u       /* vtable slots 10 and 11: its updates */
#define PERSON_UPDATE_B 0x2Cu
#define GROUP_PEOPLE_MOST 0x10000u  /* people followed down a group's list, at most */
#define GROUP_PEOPLE    0x44u
#define CROWD_NEAR      1u          /* sub_000C29C0: within 15, not drawn */
#define CROWD_FADING    3u          /*   past the fade's start */
#define TURN_HALF       0x8000u
#define PEOPLE_BANK     0x257CECu   /* -> the People bank, whose +0xC0 lists its models */
#define BANK_MODELS     0xC0u
#define MODEL_ALPHA     0x58u
#define MODEL_LOOK      0x5Cu
#define MODEL_DRAW      0x14u       /* vtable slot */
/* The return addresses of the calls the person's draw and the updates make,
 * as the game's. */
#define CROWD_PLACE_RET 0x000C2FEBu
#define CROWD_GATE_RET  0x000C3005u
#define CROWD_TURN_RET  0x000C3040u
#define CROWD_DRAW_RET  0x000C306Au
#define CROWD_WALK_RET  0x000C3A07u
#define CROWD_STEP_RET  0x000C3A52u

/* sub_000E3930 and sub_000E3BB0's object: the part's centre in view space
 * from +0x14C, its depth +0x154; bit 24 of +0x90 hides the part. They test it
 * on their layer-8 call. */
#define PART_DEPTH      0x154u
#define PART_FLAGS      0x90u
#define PART_HIDDEN     0x01000000u
#define PART_TEST_LAYER 8u

static float *dd_float(uint32_t a) { return (float *)((uint8_t *)g_xbox_mem_offset + a); }
static uint32_t dd_u32(uint32_t a) { return *(uint32_t *)((uint8_t *)g_xbox_mem_offset + a); }

static void dd_drawn(int gate, int past)
{
    draw_distance_drawn(gate, past, pad_now(), nv2a_gl_flips());
}

/* The game's gate run with each constant at the step's (draw_distance_with). */
static void dd_run(void (*gen)(void), const uint32_t *at, const unsigned char *per, int n)
{
    float *f[4];
    int i;
    for (i = 0; i < n && i < 4; i++) f[i] = dd_float(at[i]);
    draw_distance_with(f, per, i, gen);
}

/* A call through slot `slot` of self's vtable, thiscall, as the game makes
 * it: g_eax after it, or 0 when the slot isn't the game's code. */
static uint32_t dd_vcall(uint32_t self, uint32_t slot, uint32_t ra, int nargs, const uint32_t *args)
{
    uint32_t va, sv = g_ecx, r;
    recomp_func_t fn;
    va = dd_u32(dd_u32(self) + slot);
    fn = recomp_lookup_manual(va);
    if (!fn) fn = recomp_lookup(va);
    if (!fn) {
        static int said;
        if (!said++) recomp_log("[DRAW] %08X's slot +%X is %08X, not the game's code\n", self, slot, va);
        return 0;
    }
    g_ecx = self;
    r = guest_call_cdecl(fn, ra, nargs, args);
    g_ecx = sv;
    return r;
}

extern void sub_000C29C0_gen(void);
void sub_000C29C0(void)
{
    static const uint32_t at[] = { DD_K400, DD_K300 };
    static const unsigned char per[] = { 0, 0 };
    uint32_t self = g_ecx;
    if (!draw_distance_step() || !xbox_guest_span(self, PERSON_NEXT + 4)) { sub_000C29C0_gen(); return; }
    dd_run(sub_000C29C0_gen, at, per, 2);
    if (g_eax > CROWD_NEAR) dd_drawn(DRAW_CROWDS, *dd_float(self + PERSON_DEPTH) >= *dd_float(DD_K400));
}

/* The person's model in the People bank. */
static uint32_t crowd_model(uint32_t self)
{
    return dd_u32(dd_u32(dd_u32(PEOPLE_BANK) + BANK_MODELS) + dd_u32(self + PERSON_MODEL) * 4);
}

/* sub_000C2FE0, the person's draw, at 2x and up: the game's, with its fade
 * (400 - d) * 0.01 taken at the step's distances. */
extern void sub_000C2FE0_gen(void);
extern void sub_001BAAA0(void);
extern void sub_001BB330(void);
void sub_000C2FE0(void)
{
    uint32_t self = g_ecx, model, state, a[2];
    if (!draw_distance_step() || !xbox_guest_span(self, PERSON_NEXT + 4) || !xbox_guest_span(dd_u32(PEOPLE_BANK), BANK_MODELS + 4)) {
        sub_000C2FE0_gen();
        return;
    }
    g_ecx = self + PERSON_MATRIX;
    guest_call_cdecl(sub_001BAAA0, CROWD_PLACE_RET, 0, NULL);
    model = crowd_model(self);
    g_ecx = self;
    state = guest_call_cdecl(sub_000C29C0, CROWD_GATE_RET, 1, &model);
    *(uint32_t *)((uint8_t *)g_xbox_mem_offset + self + PERSON_STATE) = state;
    if (state && state != CROWD_NEAR && !(dd_u32(self + PERSON_FLAGS) & PERSON_HIDDEN)) {
        model = crowd_model(self);
        if (xbox_guest_span(model, MODEL_LOOK + 4)) {
            g_ecx = dd_u32(self + PERSON_TURN) + TURN_HALF;
            guest_call_cdecl(sub_001BB330, CROWD_TURN_RET, 0, NULL);
            *(uint32_t *)((uint8_t *)g_xbox_mem_offset + model + MODEL_LOOK) = dd_u32(self + PERSON_LOOK);
            *dd_float(model + MODEL_ALPHA) = state == CROWD_FADING
                ? draw_distance_fade(*dd_float(self + PERSON_DEPTH), *dd_float(DD_K400), *dd_float(DD_K1_100))
                : 1.0f;
            a[0] = dd_u32(self + PERSON_DRAW_A);
            a[1] = dd_u32(self + PERSON_DRAW_B);
            dd_vcall(model, MODEL_DRAW, CROWD_DRAW_RET, 2, a);
        }
    }
    g_esp += 4;   /* ret */
}

/* sub_000C39E0 and sub_000C3A20, the crowd's two updates, at 2x and up: the
 * game's, for each person within the step's distance. The second also leaves
 * out people hidden, and those never yet in range and on screen. */
static void crowd_update(uint32_t group, uint32_t slot, uint32_t ra, int to_edge)
{
    float edge = draw_distance_far(*dd_float(DD_K400));   /* not `far`: <windows.h> empties it */
    uint32_t p, n = 0;
    for (p = dd_u32(group + GROUP_PEOPLE); p && n < GROUP_PEOPLE_MOST; p = dd_u32(p + PERSON_NEXT), n++) {
        float d;
        uint32_t fl;
        if (!xbox_guest_span(p, PERSON_NEXT + 4)) break;
        d = *dd_float(p + PERSON_DEPTH);
        fl = dd_u32(p + PERSON_FLAGS);
        if (to_edge ? !(d <= edge) || (fl & PERSON_HIDDEN) || !(fl & PERSON_SHOWN) : !(d < edge)) continue;
        dd_vcall(p, slot, ra, 0, NULL);
    }
}
extern void sub_000C39E0_gen(void);
void sub_000C39E0(void)
{
    uint32_t self = g_ecx;
    if (!draw_distance_step() || !xbox_guest_span(self, GROUP_PEOPLE + 4)) { sub_000C39E0_gen(); return; }
    crowd_update(self, PERSON_UPDATE_A, CROWD_WALK_RET, 0);
    g_esp += 4;   /* ret */
}
extern void sub_000C3A20_gen(void);
void sub_000C3A20(void)
{
    uint32_t self = g_ecx;
    if (!draw_distance_step() || !xbox_guest_span(self, GROUP_PEOPLE + 4)) { sub_000C3A20_gen(); return; }
    crowd_update(self, PERSON_UPDATE_B, CROWD_STEP_RET, 1);
    g_esp += 4;   /* ret */
}

/* The depth sub_000435B0 and sub_0003BCD0 test: they move the origin, so it
 * is the top matrix's translation z. */
static float dd_origin_depth(void)
{
    uint32_t top = dd_u32(MATRIX_TOP);
    if (!xbox_guest_span(top, 4) || !xbox_guest_span(dd_u32(top), MATRIX_ORIGIN_Z + 4)) return 0.0f;
    return *dd_float(dd_u32(top) + MATRIX_ORIGIN_Z);
}

extern void sub_000435B0_gen(void);
void sub_000435B0(void)
{
    static const uint32_t at[] = { DD_K500, DD_K450, DD_K1_50 };
    static const unsigned char per[] = { 0, 0, 1 };
    float d;
    if (!draw_distance_step()) { sub_000435B0_gen(); return; }
    d = dd_origin_depth();
    dd_run(sub_000435B0_gen, at, per, 3);
    if (g_eax) dd_drawn(DRAW_PICKUPS, d > *dd_float(DD_K500));
}

extern void sub_0003BCD0_gen(void);
void sub_0003BCD0(void)
{
    static const uint32_t at[] = { DD_K400, DD_K300, DD_K1_100 };
    static const unsigned char per[] = { 0, 0, 1 };
    float d;
    if (!draw_distance_step()) { sub_0003BCD0_gen(); return; }
    d = dd_origin_depth();
    dd_run(sub_0003BCD0_gen, at, per, 3);
    if (g_eax) dd_drawn(DRAW_CHECKPOINTS, d > *dd_float(DD_K400));
}

/* sub_000B9B50(object, float *depth): 0 the near model, 1 fading (its caller
 * takes the alpha from sub_000B9C70(depth)), 2 too far, 3 off screen. */
extern void sub_000B9B50_gen(void);
void sub_000B9B50(void)
{
    static const uint32_t at[] = { DD_K400, DD_K500 };
    static const unsigned char per[] = { 0, 0 };
    uint32_t depth = dd_u32(g_esp + 8);
    if (!draw_distance_step()) { sub_000B9B50_gen(); return; }
    dd_run(sub_000B9B50_gen, at, per, 2);
    if (g_eax <= 1 && xbox_guest_span(depth, 4)) dd_drawn(DRAW_PROPS, *dd_float(depth) >= *dd_float(DD_K500));
}

/* sub_000B9C70(depth): 1 - (depth - 400) * 0.01, from 0 to 1. */
extern void sub_000B9C70_gen(void);
void sub_000B9C70(void)
{
    static const uint32_t at[] = { DD_K400, DD_K1_100 };
    static const unsigned char per[] = { 0, 1 };
    if (!draw_distance_step()) { sub_000B9C70_gen(); return; }
    dd_run(sub_000B9C70_gen, at, per, 2);
}

/* sub_000C1340(model, sphere, a, b, c), stdcall: within a the near model,
 * within b the middle one, faded to c by (c - d) / (c - b), past c not drawn.
 * b and c are the step's; a kind whose distances aren't in that order is left
 * as it is. The arguments are the caller's pushes, which it doesn't read
 * again. */
extern void sub_000C1340_gen(void);
void sub_000C1340(void)
{
    float *a, *b, *c, c_game, d = 0;
    uint32_t sphere = dd_u32(g_esp + 8);
    if (!draw_distance_step()) { sub_000C1340_gen(); return; }
    a = dd_float(g_esp + 0xC); b = dd_float(g_esp + 0x10); c = dd_float(g_esp + 0x14);
    c_game = *c;
    if (xbox_guest_span(sphere, 3 * sizeof(float))) d = dd_float(sphere)[2];
    if (*a <= *b && *b < *c) {
        *b = draw_distance_far(*b);
        *c = draw_distance_far(*c);
    }
    sub_000C1340_gen();
    if (g_eax) dd_drawn(DRAW_ENEMIES, d > c_game);
}

static void dd_part(void (*gen)(void))
{
    static const uint32_t at[] = { DD_K600 };
    static const unsigned char per[] = { 0 };
    uint32_t self = g_ecx, layer = dd_u32(g_esp + 4);
    dd_run(gen, at, per, 1);
    if (layer == PART_TEST_LAYER && xbox_guest_span(self, PART_DEPTH + 4) && !(dd_u32(self + PART_FLAGS) & PART_HIDDEN))
        dd_drawn(DRAW_PART, *dd_float(self + PART_DEPTH) > *dd_float(DD_K600));
}
extern void sub_000E3930_gen(void);
void sub_000E3930(void)
{
    if (!draw_distance_step()) { sub_000E3930_gen(); return; }
    dd_part(sub_000E3930_gen);
}
extern void sub_000E3BB0_gen(void);
void sub_000E3BB0(void)
{
    if (!draw_distance_step()) { sub_000E3BB0_gen(); return; }
    dd_part(sub_000E3BB0_gen);
}

/* Far buildings (port/draw_distance.c): the map's buildings aren't cut by
 * distance but by area. Each camera's draw makes the set of areas to draw
 * from the eye (sub_0006A970: the first area holding the eye, then the areas
 * its visible list names, a bit each in 8 words at 0x20C6C8), and the map's
 * passes, and the objects that test their area, draw only what is in it. On,
 * the override adds what the game would draw from the areas as many
 * crossings ahead as Far buildings' step, or every listed area at All
 * (draw_buildings_widen), after the game's own set is made, and the frame's
 * draw (sub_00012C80) puts the game's set back after it, so the next frame's
 * updates see the game's own. The map's shadows (sub_0006BA80, below) are
 * drawn from the game's set widened as far as Far shadows' step, never
 * further than Far buildings'.
 * The game draws its backdrop first, centred on the eye, and it writes depth
 * at its own size, which would hide the areas added beyond it: on, its loop
 * in sub_0006B6A0 draws without depth writes, between the matrix calls before
 * and after it (sub_001BA8F0, sub_001BAA50), known by their return
 * addresses, unless Developer > Far buildings test's Game's backdrop depth
 * is ticked. Off, all of them run the game's body and nothing else. Nothing
 * is wrong in these functions: the set is the game's design, made from its
 * map's data, and only the drawing is widened. */
#define AREA_SET        0x20C6C0u   /* the set's maker: +4 the map, +8 the set */
#define AREA_SET_MAP    0x04u
#define AREA_SET_BITS   0x08u
#define MAP_AREAS       0x04u       /* the map: its areas, and how many */
#define MAP_COUNT       0x08u
#define AREA_SIZE       0x154u
#define AREA_LIST       0x98u       /* the areas it shows, a dword each */
#define AREA_NLIST      0x9Cu
#define AREA_FOG_START  0xDCu       /* floats, to device +0x140 (sub_0006BBA0) */
#define AREA_FOG_END    0xE0u
#define AREA_FOG_DENSITY 0xE4u
#define BACKDROP_IN_RET  0x0006B721u   /* sub_0006B6A0's sub_001BA8F0, before the backdrop */
#define BACKDROP_OUT_RET 0x0006B75Bu   /* its sub_001BAA50, after it */
/* Each of the map's four passes draws an area's pieces one at a time, each
 * between the matrix push sub_001BA9C0 and the pop sub_001BAA50, with the
 * area's number in ebx (edi in the shadow passes): where those calls return
 * to, for where the draws come from (draw_from_piece). */
#define PIECE_PASS0_IN   0x0006B839u   /* sub_0006B6A0, pass 0 */
#define PIECE_PASS0_OUT  0x0006B892u
#define PIECE_PASS1_IN   0x0006B9C6u   /* sub_0006B8F0, pass 1 */
#define PIECE_PASS1_OUT  0x0006BA1Fu
#define PIECE_SHADOW_IN  0x0006BB25u   /* sub_0006BA80, passes 17 and 18 */
#define PIECE_SHADOW_OUT 0x0006BB4Fu
#define PIECE_PASS7_IN   0x0006C401u   /* sub_0006C360, pass 7 */
#define PIECE_PASS7_OUT  0x0006C4D9u
#define MAP_PASS_SHADOWS 17             /* the shadows' passes, 17 and 18 */
#define VIEW_NEAR        0x0022E6ACu   /* the near and far distances its sphere test takes */
#define VIEW_FAR         0x0022E6B0u
/* The Misc group's objects (vtable 0x1CA558), the best candidate for the
 * birds: one model drawn at many places, in one area. */
#define MISC_MODEL      0x58u
#define MISC_PLACES     0x184u
#define MISC_AREA       0x188u

static uint32_t s_game_set[DRAW_SET_WORDS];
static int s_set_widened;       /* s_game_set is the game's, to put back */
static DrawArea s_dd_areas[DRAW_AREAS_MAX];   /* the map's areas, while the set is widened */
static int s_dd_n;
/* Where the draws D3D starts on this thread come from (draw_from_drawn),
 * and the last piece's pass and area, so an area's first piece is known:
 * a new camera's set (sub_0006A970) starts again. */
static RECOMP_TLS int t_draw_from = DRAW_FROM_REST;
static int s_piece_pass = -1, s_piece_area = -1;

/* The map's areas, as draw_buildings_widen takes them: 0 when the map isn't
 * there. */
static int dd_areas(DrawArea *out)
{
    uint32_t map = dd_u32(AREA_SET + AREA_SET_MAP), table, n, i;
    if (!xbox_guest_span(map, MAP_COUNT + 4)) return 0;
    table = dd_u32(map + MAP_AREAS);
    n = dd_u32(map + MAP_COUNT);
    if (n > DRAW_AREAS_MAX) n = DRAW_AREAS_MAX;
    if (!n || !xbox_guest_span(table, n * AREA_SIZE)) return 0;
    for (i = 0; i < n; i++) {
        uint32_t a = table + i * AREA_SIZE;
        uint32_t list = dd_u32(a + AREA_LIST), nlist = dd_u32(a + AREA_NLIST);
        DrawArea *o = &out[i];
        o->volume = dd_float(a);
        o->nlist = nlist <= DRAW_AREAS_MAX && xbox_guest_span(list, nlist * 4) ? nlist : 0;
        o->list = o->nlist ? (const uint32_t *)((const uint8_t *)g_xbox_mem_offset + list) : NULL;
        o->fog_start = *dd_float(a + AREA_FOG_START);
        o->fog_end = *dd_float(a + AREA_FOG_END);
        o->fog_density = *dd_float(a + AREA_FOG_DENSITY);
    }
    return (int)n;
}

/* ---- the free camera's eye in no area (known bug 61) ----------------------
 * The game makes the set from its camera's eye alone, and a point in no area
 * gives an empty set: nothing of the map is drawn, nor anything that tests
 * its area, your skater among them. The game's own camera trails the player
 * inside the map's areas, and lifts when they drop; the free camera turns the
 * eye around the player at the game's distance, and so can put it outside
 * every area, as beside a tower on the way down (freecam4's tower fall). So,
 * while the free camera places the follow camera's eye (cam_eye_placed) and
 * the set made from it is empty, the set is made again from the eye the game
 * had put there that frame: the level is drawn as from where the game's
 * camera stands, and Far buildings widens that as usual. Only the set: what
 * the call answers, and the fog and light the draw takes from the eye's area
 * after it, stay as the free camera's eye gave them. (An area whose list
 * names none would give an empty set too, and is taken the same way.) Where
 * the game's eye is in no area too, the set made from it is empty as well:
 * as near the bottom of freecam5's tower fall, where the game's camera,
 * trailing the player down beside the tower, leaves the map's areas for
 * about two seconds. Then every area some list names is drawn
 * (draw_set_whole_map), as Far buildings' All draws them, for those frames
 * only. The game's own cameras are left as the game has them.
 * Nothing in sub_0006A970 is wrong: the set is the game's design, made for
 * its own camera, and the free camera is ours. Said in the log at most once a
 * second. */
#define AREA_SET_POINT 16u          /* the point made again from, on the guest stack */
extern void sub_0006A970_gen(void);
static int area_set_empty(const uint32_t set[DRAW_SET_WORDS])
{
    int w;
    for (w = 0; w < DRAW_SET_WORDS; w++)
        if (set[w]) return 0;
    return 1;
}
/* The set made again from point, as the game's own call makes it (ra, the
 * return address it was called from). */
static void area_set_remake(const float point[3], uint32_t ra)
{
    uint32_t a[1], sv_ecx = g_ecx;
    g_esp -= AREA_SET_POINT;
    memcpy((uint8_t *)g_xbox_mem_offset + g_esp, point, 3 * sizeof(float));
    a[0] = g_esp;
    g_ecx = AREA_SET;
    guest_call_cdecl(sub_0006A970_gen, ra, 1, a);
    g_ecx = sv_ecx;
    g_esp += AREA_SET_POINT;
}
static void area_set_from_game_eye(uint32_t set[DRAW_SET_WORDS], uint32_t ra)
{
    static double next;
    static DrawArea areas[DRAW_AREAS_MAX];
    const float *game_eye = NULL;
    uint32_t cam = s_cam_drawing;
    int whole;
    if (!cam || !area_set_empty(set) || cam_eye_placed(cam, &game_eye) != EYE_FREECAM) return;
    area_set_remake(game_eye, ra);
    whole = area_set_empty(set);
    if (whole) draw_set_whole_map(areas, dd_areas(areas), set);
    if (pad_now() >= next) {
        int n = 0, i;
        next = pad_now() + 1.0;
        for (i = 0; i < DRAW_AREAS_MAX; i++) n += (set[i >> 5] >> (i & 31)) & 1;
        if (whole)
            recomp_log("[FREECAM] t=%.2f camera %08X's eye is in no area, and the game's camera's too, at "
                            "(%.1f %.1f %.1f): the whole map's %d areas are drawn\n",
                    pad_now(), cam, game_eye[0], game_eye[1], game_eye[2], n);
        else
            recomp_log("[FREECAM] t=%.2f camera %08X's eye is in no area: the areas drawn are the game's "
                            "camera's, from (%.1f %.1f %.1f): %d areas\n",
                    pad_now(), cam, game_eye[0], game_eye[1], game_eye[2], n);
    }
}

/* ---- photo mode's eye in no area -------------------------------------------
 * Photo mode's camera goes through walls, under the floor and out of the
 * map, and a point in no area gives an empty set. While it places the eye
 * (s_photo_drawing), the set is made from that eye, as the game makes it;
 * empty, it is made again from the last point the eye was in an area
 * (photo_mode_area), so going through a wall shows what was seen from where
 * the camera came from, until it comes out in another area. Should that
 * give none too, every area some list names is drawn, as for the free
 * camera. The free camera's way, from the game's camera's eye, would be
 * wrong here: the game's camera stays where photo mode took over. */
static void area_set_from_photo(uint32_t set[DRAW_SET_WORDS], uint32_t eye_at, uint32_t ra)
{
    static DrawArea areas[DRAW_AREAS_MAX];
    float eye[3], from[3];
    if (!xbox_guest_span(eye_at, sizeof eye)) return;
    memcpy(eye, (uint8_t *)g_xbox_mem_offset + eye_at, sizeof eye);
    if (!photo_mode_area(area_set_empty(set), eye, from)) return;
    area_set_remake(from, ra);
    if (area_set_empty(set)) draw_set_whole_map(areas, dd_areas(areas), set);
}

/* The game's scene now, for the map's rules for one scene (draw_distance.h,
 * draw_buildings_scene): the number the mission's command 227 gave the scene
 * the game manager holds (sub_000524E0 passes the command's first word to
 * sub_00024240, which makes the scene, sub_0001E540, keeping it at +0x8C),
 * from its start to its end, loading and fading in too; DRAW_SCENE_NONE
 * without one. */
#define SCENE_NUMBER 0x8Cu
static uint32_t scene_number(void)
{
    uint32_t gm = MEM32(GAME_MANAGER), scene;
    if (!xbox_guest_span(gm, GM_ACTORS + SCENE_ACTOR * 4u + 4u)) return DRAW_SCENE_NONE;
    scene = MEM32(gm + GM_ACTORS + SCENE_ACTOR * 4u);
    if (!xbox_guest_span(scene, SCENE_NUMBER + 4u) || MEM32(scene) != SCENE_CLASS)
        return DRAW_SCENE_NONE;
    return MEM32(scene + SCENE_NUMBER);
}

/* sub_0006A970(eye), thiscall on AREA_SET: the game's set; made again from
 * the game's eye while the free camera's is in no area (above), or from the
 * last point in an area while photo mode's is in none; then, with Far
 * buildings on, the areas added to it, the map's rules taken as the game's
 * scene now has them (scene_number). */
void sub_0006A970(void)
{
    DrawArea *areas = s_dd_areas;
    uint32_t self = g_ecx, ra = GARG(0), eye_at = GARG(1);
    uint32_t *set = (uint32_t *)((uint8_t *)g_xbox_mem_offset + AREA_SET + AREA_SET_BITS);
    int n;
    sub_0006A970_gen();
    if (self != AREA_SET) return;
    s_piece_pass = s_piece_area = -1;
    if (s_photo_drawing) area_set_from_photo(set, eye_at, ra);
    else area_set_from_game_eye(set, ra);
    if (!draw_far_buildings()) return;
    n = dd_areas(areas);
    if (!n) return;
    s_dd_n = n;
    memcpy(s_game_set, set, sizeof s_game_set);
    s_set_widened = 1;
    draw_buildings_scene(scene_number());
    draw_buildings_widen(areas, n, set, pad_now(), nv2a_gl_flips());
}

/* sub_00012C80, the frame's draw: the game's set back after it, and the
 * draws by where they come from counted for the frame (draw_from_frame). */
extern void sub_00012C80_gen(void);
extern unsigned long long nv2a_gl_seethru_second(void);
void sub_00012C80(void)
{
    sub_00012C80_gen();
    if (s_set_widened) {
        memcpy((uint8_t *)g_xbox_mem_offset + AREA_SET + AREA_SET_BITS, s_game_set, sizeof s_game_set);
        s_set_widened = 0;
    }
    draw_from_frame(pad_now(), nv2a_gl_flips(), nv2a_gl_seethru_second());
}

/* A piece of one of the map's passes starts (sub_001BA9C0, below): where its
 * draws come from, the game's own area or one Far buildings adds, in view or
 * out of it, by the matrix on top of the game's stack, which the push is
 * about to copy for the piece. */
static void piece_start(int pass, int shadow, uint32_t area)
{
    float view[DRAW_VIEW_FLOATS];
    const float *m, *volume = NULL;
    uint32_t stack = dd_u32(MATRIX_STACK);
    int first = pass != s_piece_pass || (int)area != s_piece_area, k;
    s_piece_pass = pass;
    s_piece_area = (int)area;
    if (!xbox_guest_span(stack, 4) || !xbox_guest_span(dd_u32(stack), MATRIX_SIZE)) { t_draw_from = DRAW_FROM_REST; return; }
    m = dd_float(dd_u32(stack));
    view[0] = *dd_float(VIEW_NEAR);
    view[1] = *dd_float(VIEW_FAR);
    for (k = 0; k < 8; k++) view[2 + k] = *dd_float(VIEW_PLANES + 4u * (uint32_t)k);
    if (s_set_widened && area < (uint32_t)s_dd_n) volume = s_dd_areas[area].volume;
    t_draw_from = draw_from_piece(pass == 0, shadow, (int)area, first,
                                  s_set_widened ? s_game_set : NULL, volume, m, view);
}

/* Entry hooks (the generated function calls these first, and its body stays
 * the game's). sub_001BA9C0, the game's matrix push, as the map's passes call
 * it at the start of each piece, known by where it returns to: where the
 * piece's draws come from. Called from anywhere else, nothing. */
void sub_001BA9C0_enter(void)
{
    switch (dd_u32(g_esp)) {
    case PIECE_PASS0_IN:  piece_start(0, 0, g_ebx); break;
    case PIECE_PASS1_IN:  piece_start(1, 0, g_ebx); break;
    case PIECE_PASS7_IN:  piece_start(7, 0, g_ebx); break;
    case PIECE_SHADOW_IN: piece_start(MAP_PASS_SHADOWS, 1, g_edi); break;
    default: break;
    }
}

/* D3D's six calls that start a draw (each writes NV2A's BEGIN_END for it,
 * once a call): each counted by where it comes from. */
void sub_00198A10_enter(void) { draw_from_drawn(t_draw_from); }
void sub_00199060_enter(void) { draw_from_drawn(t_draw_from); }
void sub_001991C0_enter(void) { draw_from_drawn(t_draw_from); }
void sub_00199300_enter(void) { draw_from_drawn(t_draw_from); }
void sub_001993A0_enter(void) { draw_from_drawn(t_draw_from); }
void sub_001996A0_enter(void) { draw_from_drawn(t_draw_from); }

/* ---- photo mode (port/photo_mode.c): the world held -----------------------
 * The game manager has four holds of its own, a dword each from +0x40, which
 * its main loop's pass (sub_00013A80) takes up from the requests the game's
 * own calls leave (sub_000126D0, sub_000126F0, sub_00012710 and
 * sub_00012730, each on or off), before its update (sub_000123E0). While one
 * is on, the update walks the tasks with that hold's own slots in place of
 * each object's update and post-update, which do nothing for nearly every
 * object, and the frame's draw (sub_000131F0) draws each through that hold's
 * own draw slot. The fourth, at +0x4C, is the one whose draw slot is the
 * camera's usual draw (0xB3DE0, to the vtable's +0xC), so the world stays
 * drawn: the game takes it for its fades (the one at 0x6662F lets it go as a
 * fade from black ends) and its missions' held moments. Photo mode takes it,
 * once a pass, through sub_00012730, only when none of the four is on, and
 * lets it go the same way; going, the camera's view is put back as the game
 * had it. Some objects draw nothing in that hold, so while photo mode has it
 * the frame's draw runs with it down, every object drawn by its usual draw,
 * as in play: nothing has moved since. Nothing in these functions is wrong:
 * the holds are the game's design, and photo mode is ours. */
#define GM_HOLDS        0x40u       /* the game manager's holds, a dword each */
#define GM_HOLD_COUNT   4
#define GM_HOLD_PHOTO   0x4Cu       /* the fades' hold, photo mode's */
#define GM_HOLD_SET_RET 0x00066641u /* where a call of sub_00012730 returns to, at a fade's end */
extern void sub_00012730(void);

/* The map's portals, for photo mode's camera (port/photo_mode.h). The game's
 * portal manager, a static object, keeps each loaded stage's in a list, made
 * from the stage's data as it loads (sub_0006F7B0): each portal its quad as
 * two triangles, of which each keeps its first corner and points to its
 * other two in the stage's data; then the offset crossing it moves a skater
 * by, and the next. Read as they are each game frame, as the game tests
 * them (sub_0006F8C0), so a stage loaded or let go is seen at once. Only a
 * skater's step is tested against them, so photo mode tests its own;
 * nothing in the game's test is wrong: the portals are the game's design,
 * and photo mode's camera is ours. */
#define PORTALS         0x0020CC58u /* the portal manager */
#define PORTALS_FIRST   0x04u       /* its first portal; 0 for none */
#define PORTAL_TRI      0x30u       /* a triangle's size: the two from +0x00 */
#define PORTAL_TRI_B    0x20u       /* a triangle's second corner, a pointer */
#define PORTAL_TRI_C    0x24u       /* and its third */
#define PORTAL_BY       0x60u       /* the offset */
#define PORTAL_NEXT     0x70u
#define PORTAL_SIZE     0x74u

static int photo_portals(PHOTO_PORTAL out[PHOTO_PORTALS_MOST])
{
    static int said;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t p = *(const uint32_t *)(m + PORTALS + PORTALS_FIRST), tri, b, c;
    int n = 0, t;
    for (; p; p = *(const uint32_t *)(m + p + PORTAL_NEXT)) {
        if (!xbox_guest_span(p, PORTAL_SIZE)) break;
        if (n == PHOTO_PORTALS_MOST) {
            if (!said) {
                said = 1;
                recomp_log("[PHOTO] the map has more than %d portals; photo mode's camera goes "
                                "through the first %d\n", PHOTO_PORTALS_MOST, PHOTO_PORTALS_MOST);
            }
            break;
        }
        for (t = 0; t < 2; t++) {
            tri = p + PORTAL_TRI * (uint32_t)t;
            b = *(const uint32_t *)(m + tri + PORTAL_TRI_B);
            c = *(const uint32_t *)(m + tri + PORTAL_TRI_C);
            if (!xbox_guest_span(b, sizeof out[n].tri[t][1]) || !xbox_guest_span(c, sizeof out[n].tri[t][2])) break;
            memcpy(out[n].tri[t][0], m + tri, sizeof out[n].tri[t][0]);
            memcpy(out[n].tri[t][1], m + b, sizeof out[n].tri[t][1]);
            memcpy(out[n].tri[t][2], m + c, sizeof out[n].tri[t][2]);
        }
        if (t < 2) break;
        memcpy(out[n].by, m + p + PORTAL_BY, sizeof out[n].by);
        n++;
    }
    return n;
}

void photo_frame(uint32_t gm)
{
    static PHOTO_PORTAL portals[PHOTO_PORTALS_MOST];
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    PLAYBACK_STATE ps = playback_state();
    PHOTO_GAME g;
    uint32_t a[1], cam, sv_ecx;
    float eye[3], look[3];
    int i, act;
    if (!xbox_guest_span(gm, GM_HOLDS + 4 * GM_HOLD_COUNT)) return;
    g.holds = 0;
    for (i = 0; i < GM_HOLD_COUNT; i++)
        if (*(const uint32_t *)(m + gm + GM_HOLDS + 4u * i)) g.holds |= 1u << i;
    g.playback = ps == PLAYBACK_RECORDING || ps == PLAYBACK_PLAYING || ps == PLAYBACK_WAITING;
    g.portals = portals;
    g.nportals = photo_mode_ticked() ? photo_portals(portals) : 0;     /* only photo mode's camera needs them */
    act = photo_mode_frame(&g);
    if (act == PHOTO_NOTHING) return;
    if (act == PHOTO_ASK_LET_GO && photo_mode_game_view(&cam, eye, look)
     && xbox_guest_span(cam, CAM_VIEW_TARGET + sizeof look)) {
        memcpy(m + cam + CAM_VIEW_EYE, eye, sizeof eye);
        memcpy(m + cam + CAM_VIEW_TARGET, look, sizeof look);
    }
    a[0] = act == PHOTO_ASK_HOLD;
    sv_ecx = g_ecx;
    g_ecx = gm;
    guest_call_cdecl(sub_00012730, GM_HOLD_SET_RET, 1, a);
    g_ecx = sv_ecx;
}

/* The game's own frame's draw (sub_000131F0_gen), called from that
 * function's hook (with the cutscene prompt's), thiscall on the game
 * manager: as in play while photo mode holds the world (above). */
void photo_draw(void)
{
    uint32_t gm = g_ecx, *hold, was;
    if (!photo_mode_holding() || !xbox_guest_span(gm, GM_HOLD_PHOTO + 4)) {
        sub_000131F0_gen();
        return;
    }
    hold = (uint32_t *)((uint8_t *)g_xbox_mem_offset + gm + GM_HOLD_PHOTO);
    was = *hold;
    *hold = 0;
    sub_000131F0_gen();
    *hold = was;
}

/* ---- your own skater not drawn whole: the log (known bug 61) ---------------
 * The skaters' draw (sub_00081860, thiscall on the skater) first finds the
 * skater's area (sub_0006AAA0 on AREA_SET, from a point of its own and its
 * last area at +0xA40; -1 for none), and draws nothing of a skater whose area
 * isn't in the set drawn from the eye (sub_0006AC10, which answers 0 for -1
 * too). Then, for the skater whose camera the frame is drawn from (its
 * camera's id at +0xC98 finds it, sub_000128C0, and that camera's +8 is the
 * object manager's +0x87F0), in every state (+0xE50) but 0x14 to 0x16 and
 * 0x1A, it fades the skater by its camera's distance (+0x230): not drawn
 * under CAM_SKATER_HIDDEN, faded by CAM_SKATER_FADE a unit from there to
 * CAM_SKATER_WHOLE, and never past the skater's own +0xC40; at 0, nothing of
 * it is drawn. The free camera's eye came nearer than the game's camera does
 * (known bug 61); this says, at most once a second each, when your own
 * skater isn't drawn whole and why: its area, or its camera's distance and
 * what placed that camera's eye (cam_eye_by). It hooks the area test where
 * the skaters' draw makes it, known by its return address, and reads the
 * rest as the draw does, without calling anything. Nothing in these
 * functions is wrong: the answers are the game's, and this only says them,
 * but for one (sub_0006AC10's hook, below). */
#define GAME_FRAME_CAM     0x87F0u     /* the id the camera the frame is drawn from is known by */
#define CHR_LAST_AREA      0xA40u      /* the area it was last in */
#define CHR_CAM_ID         0xC98u      /* its camera's id */
#define CHR_ALPHA_MOST     0xC40u      /* the most it is drawn at, 0 to 1 */
#define CHR_STATE          0xE50u      /* its state: */
#define CHR_STATE_UNFADED_LO 0x14u     /*   0x14 to 0x16 and 0x1A aren't faded by the camera */
#define CHR_STATE_UNFADED_HI 0x16u
#define CHR_STATE_UNFADED  0x1Au
#define SKATER_AREA_RET    0x000819D5u /* where the skaters' draw's area test returns to */

/* The camera of skater, when it is the camera the frame is drawn from: your
 * own skater's. 0 for another skater. */
static uint32_t skater_frame_cam(uint32_t skater)
{
    uint32_t gm = dd_u32(GAME_MANAGER), id, at, cam;
    if (!xbox_guest_span(skater, CHR_STATE + 4) || !xbox_guest_span(gm, GAME_FRAME_CAM + 4)) return 0;
    id = dd_u32(skater + CHR_CAM_ID);
    at = gm + GM_ACTORS + id * 4;
    if ((int32_t)id < 0 || at < gm || !xbox_guest_span(at, 4)) return 0;
    cam = dd_u32(at);
    if (!xbox_guest_span(cam, CAM_DISTANCE + 4) || dd_u32(cam + CAM_ID) != dd_u32(gm + GAME_FRAME_CAM))
        return 0;
    return cam;
}

/* Your own skater, whose camera is cam (skater_frame_cam). */
static void skater_drawn_log(uint32_t skater, uint32_t cam, int32_t area, uint32_t in_set)
{
    static double next_area, next_fade;
    uint32_t state;
    float d, whole, hidden, alpha, most;
    if (!in_set) {
        if (pad_now() >= next_area) {
            next_area = pad_now() + 1.0;
            if (area < 0)
                recomp_log("[SKATER] t=%.2f your skater %08X isn't drawn: it is in no area (it was last in %d)\n",
                        pad_now(), skater, (int32_t)dd_u32(skater + CHR_LAST_AREA));
            else
                recomp_log("[SKATER] t=%.2f your skater %08X isn't drawn: its area, %d, isn't in the set drawn from the eye (%s)\n",
                        pad_now(), skater, area,
                        s_set_widened ? "widened by Far buildings" : "the game's own");
        }
        return;
    }
    state = dd_u32(skater + CHR_STATE);
    if ((state >= CHR_STATE_UNFADED_LO && state <= CHR_STATE_UNFADED_HI) || state == CHR_STATE_UNFADED)
        return;
    d = *dd_float(cam + CAM_DISTANCE);
    whole = *dd_float(CAM_SKATER_WHOLE);
    hidden = *dd_float(CAM_SKATER_HIDDEN);
    if (!(d < whole) || pad_now() < next_fade) return;
    next_fade = pad_now() + 1.0;
    alpha = d < hidden ? 0 : (d - hidden) * *dd_float(CAM_SKATER_FADE);
    most = *dd_float(skater + CHR_ALPHA_MOST);
    if (alpha > most) alpha = most;
    recomp_log("[SKATER] t=%.2f your skater %08X %s %.0f%%: its camera %08X's eye is %.1f from it (not drawn under %.0f, whole from %.0f), placed by %s\n",
            pad_now(), skater, alpha > 0 ? "drawn at" : "isn't drawn, at", alpha * 100, cam, d,
            hidden, whole, cam_eye_by(cam));
}

/* sub_0006AC10(area), thiscall on AREA_SET: whether area is in the set.
 * Where the skaters' draw asks it, for your own skater in no area (-1) while
 * the free camera places its camera's eye: yes, so it is drawn. The game
 * hides a skater whose point is in no area, whatever the camera; in
 * freecam4's tower fall your skater's point was in no area for two seconds,
 * as well as the free camera's eye (sub_0006A970, above), and the skater was
 * gone. The free camera turns around your skater, which is what it shows, so
 * it is drawn while the free camera places the eye. Every other skater, and
 * yours with the game's own camera, keep the game's answer. */
extern void sub_0006AC10_gen(void);
void sub_0006AC10(void)
{
    uint32_t from = GARG(0), self = g_ecx, skater = g_ebx, cam;
    int32_t area = (int32_t)GARG(1);
    sub_0006AC10_gen();
    if (from != SKATER_AREA_RET || self != AREA_SET) return;
    cam = skater_frame_cam(skater);
    if (!cam) return;                   /* not the skater the frame is drawn for */
    if (area < 0 && !g_eax && cam_eye_placed(cam, NULL) == EYE_FREECAM) {
        static double next;
        g_eax = 1;
        if (pad_now() >= next) {
            next = pad_now() + 1.0;
            recomp_log("[SKATER] t=%.2f your skater %08X is in no area: drawn, as the free camera places its camera's eye\n",
                    pad_now(), skater);
        }
    }
    skater_drawn_log(skater, cam, area, g_eax);
}

/* sub_0006BA80, thiscall on the map task's +0x44: the map's shadows. The map
 * task's pass switch (sub_00074CB0) sends its passes 17 and 18 here while
 * task 9 is there; in play the [DRAW] line counts one call a frame while the
 * set is widened. It draws the pieces of type 2 (+0x44) of every area in the
 * set, untextured: the map's shadow volumes, which the stencil counts. With
 * the set widened, they are drawn from the game's set widened as far as Far
 * shadows' step, which is the widened set itself when the two rows are at
 * the same step, and from the game's own with Far shadows off; the widened
 * set is put back after (draw_buildings_shadows), as the far areas' volumes
 * take the shadow off the walls in front of them (known bug 52). Nothing is
 * wrong in this function: the cause is the widening, and this is where Far
 * buildings keeps it from the shadows as far as Far shadows says. */
extern void sub_0006BA80_gen(void);
void sub_0006BA80(void)
{
    if (!s_set_widened) { sub_0006BA80_gen(); return; }
    draw_buildings_shadows((uint32_t *)((uint8_t *)g_xbox_mem_offset + AREA_SET + AREA_SET_BITS),
                           s_game_set, sub_0006BA80_gen);
}

/* The device's depth writes on or off, as the game sets them. */
static void dd_zwrite(uint32_t on, uint32_t ra)
{
    uint32_t dev = dd_u32(GAME_DEVICE), va, a[2];
    recomp_func_t fn;
    if (!xbox_guest_span(dev, 4) || !xbox_guest_span(dd_u32(dev), DEV_Z_WRITE + 4)) return;
    va = dd_u32(dd_u32(dev) + DEV_Z_WRITE);
    fn = recomp_lookup_manual(va);
    if (!fn) fn = recomp_lookup(va);
    if (!fn) {
        static int said;
        if (!said++) recomp_log("[DRAW] the device's depth writes are %08X, not the game's code\n", va);
        return;
    }
    a[0] = dev;
    a[1] = on;
    guest_call_cdecl(fn, ra, 2, a);
}

static int s_backdrop_zwrite = -1;  /* the depth writes to put back after the backdrop */

extern void sub_001BA8F0_gen(void);
void sub_001BA8F0(void)
{
    uint32_t ra = dd_u32(g_esp);
    sub_001BA8F0_gen();
    /* Developer > Far buildings test's Game's backdrop depth leaves them as
     * the game sets them (draw_far_test_backdrop). */
    if (ra == BACKDROP_IN_RET && draw_far_buildings() && !draw_far_test_backdrop() && s_backdrop_zwrite < 0) {
        s_backdrop_zwrite = (int)(dd_u32(RS_ZWRITE) != 0);
        dd_zwrite(0, ra);
    }
}

extern void sub_001BAA50_gen(void);
void sub_001BAA50(void)
{
    uint32_t ra = dd_u32(g_esp);
    sub_001BAA50_gen();
    if (ra == PIECE_PASS0_OUT || ra == PIECE_PASS1_OUT || ra == PIECE_PASS7_OUT
     || ra == PIECE_SHADOW_OUT)
        t_draw_from = DRAW_FROM_REST;   /* the piece's draws are done */
    if (ra == BACKDROP_OUT_RET && s_backdrop_zwrite >= 0) {
        dd_zwrite((uint32_t)s_backdrop_zwrite, ra);
        s_backdrop_zwrite = -1;
    }
}

/* sub_000402C0 and sub_00040300, the Misc group's draws: with Far buildings
 * on, each object's model, area and places go to the log (draw_misc_drawn),
 * to tell which are the birds. */
static void dd_misc(uint32_t self)
{
    if (!draw_far_buildings() || !xbox_guest_span(self, MISC_AREA + 4)) return;
    draw_misc_drawn(self, dd_u32(self + MISC_MODEL), dd_u32(self + MISC_AREA), dd_u32(self + MISC_PLACES));
}
extern void sub_000402C0_gen(void);
void sub_000402C0(void)
{
    dd_misc(g_ecx);
    sub_000402C0_gen();
}
extern void sub_00040300_gen(void);
void sub_00040300(void)
{
    dd_misc(g_ecx);
    sub_00040300_gen();
}
