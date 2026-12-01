/* Skip cutscenes. Moved from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "cutscene_skip.h"
#include "playback.h"

/* ---- Skip cutscenes (cutscene_skip.h) ---------------------------------------
 * The scene's update, sub_00023790 (class 0x1C4BA8, slot +0x10, this in ecx,
 * no arguments), plays it frame by frame; at its last frame, and for the
 * game's own skip of a scene the save has seen (A or Start pressed this
 * frame, bit 2 or 0 of the word at PAD_PRESSED), it calls the scene's end,
 * sub_0001E8C0 (thiscall, no arguments): the scene marked seen, the fade
 * back to play, its actors, sound and resources let go, and the scene and
 * its holder removed, so the mission's flow carries on. Here, after the
 * update, a scene that still plays (still the one in the game manager's
 * slot SCENE_ACTOR, its class, state SCENE_PLAYING) has the frame's A
 * press counted (cutscene_skip_frame), and at a second press its end is
 * called as the update calls it, from the update's own call site. With the
 * option on, that is the one way out of a scene: the game's own skip of a
 * scene seen before (its seen test, sub_0003A8C0, at 0x238F4) is told "not
 * seen", so a scene seen before takes the two presses too (spriteice, 13:48
 * UTC on 16 November 2026: "a single rule with our option ticked only,
 * without is the games default"). Off, nothing is changed. Nothing
 * in these functions, the recompiler or the runtime is wrong: this reaches
 * the end the game already has, sooner. The idea is Miggas's (JSRF-Recomp)
 * and mstan's (JSRFRecomp), whose code isn't used.
 *
 * The prompt is drawn at the end of the frame's draw, sub_000131F0 (the
 * game manager's, this in ecx, no arguments; its one caller, sub_00013930,
 * calls it on every frame that draws and then presents), after every view
 * the game draws, so it is drawn in a scene, when the HUD isn't. (Build 3
 * drew it after the font's own last pass of the frame, sub_0003C310's pass
 * 8, which a scene's frames don't run: the presses worked and the prompt
 * never showed.) The device's BeginScene and EndScene (vtable 0x1E0F00,
 * +0xB0 and +0xB4, both sub_0014D080) do nothing, so a draw after the
 * frame's EndScene and before its Present is drawn as any other. Each of the
 * prompt's pieces goes through sub_0003D610, the font's call that draws at
 * once (sub_0003D210: its glyphs made, then the font's own draw, passes 7
 * and 8, which set the blend and textures they need), between marks of a
 * HUD piece of its own (WIDE_HUD_SKIP): the bottom right, as the gauge, so
 * widescreen and HUD scale move and size it with the HUD. Each piece's
 * width is read back from the pen the font leaves (FONT_PEN_X), for the
 * next frame's places. The first draw, and a frame without the font, are
 * logged once.
 *
 * The A on the prompt is the game's own: the green A button its message
 * boxes show (spriteice, 11:26 UTC on 16 November 2026: "the xbox green A
 * button when skipping text dialogue"), drawn as the box draws it
 * (prompt_a_draw, below). Where the game has no such model loaded, the
 * font's cap and A are drawn in its place, and the log says so once.
 * tests/cutscene_skip checks the presses, the fades and the places; that a
 * scene ends cleanly, and how the prompt looks, need the game: the test
 * build's steps. A scene starting to play, and ending, is an anchor for
 * input playback (port/playback.c), whether or not it was skipped. */
#define SCENE_STATE      0x88u        /* 0 loading, 1 fading in, 2 playing */
#define SCENE_PLAYING    2u
#define SCENE_END_RA     0x00023915u  /* after the update's own call of sub_0001E8C0 */
#define SCENE_SEEN_RA    0x000238F9u  /* after the update's call of sub_0003A8C0, for its own skip */
#define PAD_PRESSED_A    0x04u
extern void sub_00023790_gen(void);
extern void sub_0001E8C0(void);
extern void sub_000131F0_gen(void);
extern void sub_0003D610(void);
/* The scene at scene is still the one the game manager has, and plays. */
static int scene_playing(uint32_t scene)
{
    uint32_t gm = MEM32(GAME_MANAGER);
    return gm && scene && MEM32(gm + GM_ACTORS + SCENE_ACTOR * 4u) == scene
        && MEM32(scene) == SCENE_CLASS && MEM32(scene + SCENE_STATE) == SCENE_PLAYING;
}
void sub_00023790(void)
{
    const uint32_t scene = g_ecx;
    const int was = scene_playing(scene);
    sub_00023790_gen();
    if (cutscene_skip_on() && scene_playing(scene)
        && cutscene_skip_frame(scene, (MEM8(PAD_PRESSED) & PAD_PRESSED_A) != 0, jsrf_now())) {
        const uint32_t sv_ecx = g_ecx;
        g_ecx = scene;
        guest_call_cdecl(sub_0001E8C0, SCENE_END_RA, 0, NULL);
        g_ecx = sv_ecx;
    }
    if (scene_playing(scene) != was)
        playback_anchor(was ? PLAYBACK_SCENE_END : PLAYBACK_SCENE, 0, game_random());
}

/* Rival previews (spriteice, 12:58 UTC on 16 November 2026: "skip
 * cutscenes also cover skater previews (eg watching monster jam skate to
 * their location in stg10 0121)"; known bug 82, 8:30pm on 24 November 2026:
 * "cant skip beats follow skater scenes in dogenzaka hill"). A preview isn't
 * a scene object: its mission plays it, and waits on its rival's arrival.
 * Its trigger 27 [slot] (the trigger scan's case at 0x5718B) holds when the
 * game manager's actor in slot slot + RIVAL_SLOT_FIRST is there, its state
 * (RIVAL_STATE) RIVAL_IDLE or RIVAL_ARRIVED and its RIVAL_LINK 0, and sets
 * the arrival's flag; the mission's actions then remove the rival (77, at
 * 0x596C9), take the bars away (207) and set the preview's seen bit (210),
 * and its events play a scene where it has one (227) and end it (230). The
 * rival (class RIVAL_CLASS, its update sub_000A76E0) replays its run in
 * state RIVAL_ON_RUN (0xA8023): its records from the one at RIVAL_RECORD,
 * the frames left of the current one at RIVAL_FRAMES_LEFT, RIVAL_STARTING
 * set until its first frame loads the first record. When the last record's
 * frames run out it sets RIVAL_ARRIVED (0xA8083), or in game modes 2 and 3
 * removes itself (0xA806E). 22 missions play a preview this way; every one
 * has one rival, in slot 1.
 *
 * With Skip cutscenes on, after the events scan (sub_00057DE0) has found
 * nothing and no scene is there, a rival the mission waits on
 * (cutscene_skip_rivals, over its trigger list) that is still on its run
 * (its first frame done) has the frame's A press counted
 * (cutscene_skip_frame, keyed by the rival), and at the second press its
 * run jumps to its last record (cutscene_skip_run_last) with one frame of
 * it left: its next update ends the run its own way, and the mission plays
 * the arrival its own way, as if the run had played out. That is every
 * preview, whether the game has a skip of its own for it (command 249) or
 * not: the 249's seen test (sub_0003A8C0, from the scan at 0x57E8B) is
 * answered "not seen" while the option is on, so the game's one-press skip
 * of a preview seen before is left out, as for scenes. The prompt goes when
 * the run is over, the presses no longer counted. Nothing in these
 * functions, the recompiler or the runtime is wrong: this reaches the end
 * the rival's run already has, sooner.
 *
 * Until known bug 82 a preview was known by its events list's shape (only
 * ends and the game's own skips, at least one 249), which five previews
 * don't have (0111, 0242, 0701, 0817, 0876), and was ended by a
 * reconstruction of its end, which jumped over what the mission does at the
 * arrival (known bug 68: the bars). Now the mission's own script does all
 * of it. After a skip the log says when the rival has arrived, and a
 * RECOMP_CHECK says once if it hasn't within ARRIVAL_WAIT seconds: trigger
 * 27 would then not hold, and the preview would wait. */
#define PREVIEW_SEEN_RA   0x00057E90u  /* the events scan's call of sub_0003A8C0 for command 249 */
#define RUNNER_SCRIPT     0x1040u      /* the stage script runner's (ecx's) mission script */
#define SCRIPT_TRIGGERS   0x17Cu       /* its trigger list, and the count after it */
#define RIVAL_SLOT_FIRST  0x0Cu        /* a mission's rival n is the game manager's actor n + this */
#define RIVAL_CLASS       0x001CD570u  /* the rival's class (its vtable) */
#define RIVAL_STARTING    0x50u        /* set until its run's first frame */
#define RIVAL_FRAMES_LEFT 0x54u        /* the frames left of its current record */
#define RIVAL_RECORD      0x58u        /* its current record */
#define RIVAL_LINK        0x8B0u       /* 0 for trigger 27 to hold (a link its update keeps; not read further) */
#define RIVAL_STATE       0x8B4u
#define RIVAL_IDLE        0u           /* ... which trigger 27 takes as arrived, */
#define RIVAL_ON_RUN      1u           /* ... replaying its run, */
#define RIVAL_ARRIVED     6u           /* ... and its run over */
#define RIVAL_SLOTS       4            /* rivals one mission waits on, at most */
#define ARRIVAL_WAIT      1.0          /* seconds a skipped rival has to arrive */
extern void sub_0003A8C0_gen(void);
void sub_0003A8C0(void)
{
    const uint32_t ra = MEM32(g_esp);
    sub_0003A8C0_gen();
    if (cutscene_skip_on() && (ra == SCENE_SEEN_RA || ra == PREVIEW_SEEN_RA))
        g_eax = 0;      /* the game's own skip left out: the two presses instead */
}

static int scene_there(void)
{
    uint32_t gm = MEM32(GAME_MANAGER);
    return gm && MEM32(gm + GM_ACTORS + SCENE_ACTOR * 4u) != 0;
}
/* The rival in a mission's slot, as the game's actor lookup (sub_000128C0)
 * finds it, if it is one; else 0. */
static uint32_t rival_actor(uint32_t slot)
{
    const uint32_t gm = MEM32(GAME_MANAGER);
    const uint32_t at = slot + RIVAL_SLOT_FIRST;
    const uint32_t actor = gm && (int32_t)at >= 0 ? MEM32(gm + GM_ACTORS + at * 4u) : 0;
    return actor && MEM32(actor) == RIVAL_CLASS ? actor : 0;
}
/* Trigger 27's test of a rival (0x5718B). */
static int rival_arrived(uint32_t actor)
{
    const uint32_t state = MEM32(actor + RIVAL_STATE);
    return (state == RIVAL_IDLE || state == RIVAL_ARRIVED) && MEM32(actor + RIVAL_LINK) == 0;
}
void preview_skip(uint32_t runner)
{
    static uint32_t s_told, s_skipped, s_skipped_slot;
    static double s_skipped_at;
    uint32_t script, slots[RIVAL_SLOTS], slot = 0, actor = 0, record, last;
    int count, k;
    const double now = jsrf_now();
    if (s_skipped) {
        const uint32_t there = rival_actor(s_skipped_slot);
        if (there != s_skipped || rival_arrived(there)) {
            recomp_log("[SKIP] t=%.2f the rival in slot %u has arrived, %.2f s after the skip: the "
                    "mission plays its arrival\n", now, s_skipped_slot, now - s_skipped_at);
            s_skipped = 0;
        } else if (!RECOMP_CHECK(now - s_skipped_at < ARRIVAL_WAIT, "the rival in slot %u (%08X) hasn't "
                                 "arrived %.2f s after its run was ended: state %u, link %08X",
                                 s_skipped_slot, there, now - s_skipped_at, MEM32(there + RIVAL_STATE),
                                 MEM32(there + RIVAL_LINK))) {
            s_skipped = 0;
        }
    }
    if ((int32_t)g_eax >= 0 || !cutscene_skip_on() || scene_there()) return;
    script = MEM32(runner + RUNNER_SCRIPT);
    if (!script) return;
    count = cutscene_skip_rivals((const uint8_t *)g_xbox_mem_offset, MEM32(script + SCRIPT_TRIGGERS),
                                 MEM32(script + SCRIPT_TRIGGERS + 4u), slots, RIVAL_SLOTS);
    for (k = 0; k < count && !actor; k++) {
        const uint32_t a = rival_actor(slots[k]);
        if (a && MEM32(a + RIVAL_STATE) == RIVAL_ON_RUN && !MEM32(a + RIVAL_STARTING)) {
            actor = a;
            slot = slots[k];
        }
    }
    if (!actor) {
        s_told = 0;     /* the next preview told, even at the same address */
        return;
    }
    if (actor != s_told) {
        s_told = actor;
        recomp_log("[SKIP] t=%.2f a preview plays: the mission waits on its rival in slot %u (%08X), "
                "on its run: two presses of A end it\n", now, slot, actor);
    }
    if (!cutscene_skip_frame(actor, (MEM8(PAD_PRESSED) & PAD_PRESSED_A) != 0, now)) return;
    record = MEM32(actor + RIVAL_RECORD);
    last = cutscene_skip_run_last((const uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), record);
    if (!last) {
        recomp_log("[SKIP] t=%.2f the rival in slot %u has no last record from %08X: its preview "
                "plays on\n", now, slot, record);
        return;
    }
    MEM32(actor + RIVAL_RECORD) = last;
    MEM32(actor + RIVAL_FRAMES_LEFT) = 1;
    s_skipped = actor;
    s_skipped_slot = slot;
    s_skipped_at = now;
    recomp_log("[SKIP] t=%.2f the preview ends: the run of the rival in slot %u (%08X) jumps from its "
            "record at %08X to its last, at %08X, with one frame left, for the rival to end it and the "
            "mission to play the arrival\n", now, slot, actor, record, last);
}
/* Widths of the prompt's pieces at its own size, as the font last drew
 * them; before the first draw, a guess (the first frame is drawn clear).
 * The cap's guess is the line's height times CUTSCENE_SKIP_CAP_SIZE, which
 * it keeps while the game's A is drawn there and the font's cap isn't. */
#define PROMPT_WIDTH_GUESS { 52.0f, 19.5f, 12.0f, 120.0f }   /* each piece's, in the font's units */
float s_prompt_width[CUTSCENE_SKIP_PIECES] = PROMPT_WIDTH_GUESS;
int s_prompt_logged, s_prompt_no_font;

