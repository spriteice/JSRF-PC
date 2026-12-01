/* What port/overrides/'s files share: the guest's registers and memory, the
 * game's objects as the overrides read them, and the helpers more than one
 * subsystem's hooks call (the game's clock, a call of the game's code, the
 * logs' switches). Moved from port/recomp_manual.c as it was. */

#ifndef OVERRIDES_H
#define OVERRIDES_H


#include <stdio.h>
#include <stdlib.h>
#include <unistd.h>
#include <stdint.h>
#include <stddef.h>
#include <math.h>
#include "platform/recomp_check.h"
#include "platform/switches.h"
#include "platform/recomp_log.h"
double jsrf_now(void);          /* the game's clock, in seconds (runtime.c) */

/* The Win32 shim's thread id, so traces here and the kernel's [WAITLOG]
 * name the same thread. (On Windows it is the real one, from <windows.h>.) */
#if !defined(_WIN32)
extern uint32_t GetCurrentThreadId(void);
#else
#include "platform/xbox_winnt.h"     /* <windows.h>, as the runtime includes it */
#endif

/* ── ICALL trace ring buffer ───────────────────────────────── */

/*
 * These globals are written by the RECOMP_ICALL macro (defined in
 * recomp_types.h) every time an indirect call is dispatched. When a
 * crash occurs, the VEH handler or recomp_icall_fail_log() can dump
 * the last 16 call targets to help you trace what happened.
 *
 * The runtime owns them: xbox_kernel defines all three in
 * src/kernel/xbox_memory_layout.c, and recomp_types.h declares them extern.
 * Declare, do not define -- a definition here as well is a duplicate symbol,
 * and a project copied from this template failed to link on all three:
 *
 *   xbox_memory_layout.obj : error LNK2005: g_icall_count already defined
 *                            in recomp_manual.obj
 */
extern volatile uint32_t g_icall_trace[16];
extern volatile uint32_t g_icall_trace_idx;
extern volatile uint64_t g_icall_count;

typedef void (*recomp_func_t)(void);

/* ── Register state (defined in xbox_memory_layout.c) ──────── */

#include "recomp/gen/recomp_types.h"
#include "guest_callers.h"
#include "xbox_memory_layout.h"   /* xbox_guest_span, the guest's RAM */
#include "kernel.h"               /* the kernel's and the XDK's constants: file access, the contiguous memory */
#include <time.h>
#include "cutscene_skip.h"
extern ptrdiff_t g_xbox_mem_offset;

#define GARG(n) (*(uint32_t *)((uint8_t *)g_xbox_mem_offset + g_esp + 4 * (n)))

/* ---- the game's objects, as the overrides read them -------------------------
 * What hooks in more than one section read of the game's own: the game
 * manager and a character's fields, a camera's view, where the code's
 * libraries start, the graphics device with its fields and vtable's slots,
 * D3D's render states and textures as the device has them, the matrix
 * stack, the culling planes, the title's texture table, the font's draws,
 * the pad driver's table, and the progress object with its story flags.
 * A section's own names are in that section. */
#define GAME_MANAGER     0x0022FCE0u  /* the pointer to the game manager (MUSIC_OBJECTS) */
#define GM_ACTORS        0x98u        /* the game manager's actors, one pointer each */
#define GM_VARS          0x7868u      /* its variables, a word each (sub_000127C0 sets one) */
#define GM_VAR_COUNT     0x800u       /* the variables JSRF_GMVAR_SET may set */
#define CHR_POSITION     0xCA4u       /* where it is: x, y and z (JSRF_TELEPORT puts the player there) */
#define CHR_BOOST_TIMER  0xE60u       /* the boost's timer, set from its parameters as B starts one (sub_0009C6A5) */
#define CHR_CANS         0xFA0u       /* its spray cans: sub_0007FC90 checks them against a boost's cost */
#define CAM_VIEW_EYE     0x044u       /* a camera's eye, the view is built from (sub_000A28B0 puts it there) */
#define CAM_VIEW_TARGET  0x05Cu       /* and what it looks at: up on the stick is from one to the other */
#define CRI_LIBRARY      0x00138000u  /* where the CRI library's code starts (to 0x145000): the game's own is below */
#define JSRF_TEXT_END    0x0018CB40u  /* where .text ends, and the D3D library's section starts */
#define GAME_DEVICE      0x00251D6Cu  /* the pointer to the game's own graphics device */
#define DEV_CLASS        0x001E0F00u  /* that device's class (its vtable) */
#define DEV_NEAR         0x40u        /* the device's near plane: where the view starts, ahead of the eye, */
#define DEV_FAR          0x44u        /*   its far plane, */
#define DEV_ANGLE        0x48u        /*   the view's width, 0x10000 a turn, */
#define DEV_OFFSET       0x4Cu
#define DEV_FOCAL        0x50u        /*   the viewport's half width over the half angle's tangent, */
#define DEV_TAN_HALF     0x54u        /*   tan of half the view's width (SetCamera, sub_00153FE0), */
#define DEV_TALL         0x60u        /*   the height's focal length, as a share of DEV_FOCAL */
#define DEV_VIEWPORT     0x78u        /* its vtable's slots: (device, RECT *) */
#define DEV_PROJECTION   0x7Cu        /*   (device, angle, near, far) */
#define DEV_DEPTH_OFFSET 0x84u        /*   (device, offset) */
#define DEV_BLEND        0x124u       /*   (device, on): alpha blending */
#define DEV_Z_WRITE      0x130u       /*   (device, D3D's ZWRITEENABLE) */
#define DEV_Z_FUNC       0x134u       /*   (device, D3D's ZFUNC) */
#define DEV_SET_TEXTURE  0x144u       /*   (device, stage, texture), -1 for none */
#define DEV_STAGE_OPS    0x148u       /*   (device, stage, -> six states) */
#define DEV_ALPHA_TEST   0x1C4u       /*   (device, on) */
#define RS_ZFUNC         0x0019E1C4u  /* D3D's render states as the device has them now: ZFUNC, */
#define RS_ZWRITE        0x0019E1E0u  /*   and ZWRITEENABLE */
#define GAME_STAGE0_SET  0x00251D54u  /* the texture the game last set on stage 0 */
#define GAME_STAGE1_SET  0x00251D58u  /*   and on stage 1 */
#define MATRIX_STACK     0x00264C04u  /* -> the game's matrix stack: +0 its top, a pointer to the matrix */
#define MATRIX_SIZE      64u          /* a matrix, 4 by 4 floats */
#define VIEW_PLANES      0x00264E78u  /* the culling frustum's planes (sub_00153A90), 8 floats: the sides' at [2] to [5] */
#define TEX_TABLE        0x00264F68u  /* -> the title's textures, a D3D texture for each handle (a place), */
#define TEX_TABLE_COUNT  0x00264F70u  /*   and its handles */
#define FONT_CALL_ARGS   7u           /* the font's draws (sub_0003D5D0, sub_0003D610): x, y, spacing, colour, */
                                      /*   the two scales and the text */
#define GAME_MAIN_PORT   0x00251F20u  /* the main pad's port, which the game looks up each time (sub_0004EBC0) */
#define PAD_TABLE        0x00251DE4u  /* the pad driver's table, an entry for each */
#define PAD_ENTRY_SIZE   0x40u
#define PAD_ENTRIES      5u           /* the four ports' and the main pad's */
#define PAD_HELD         0x00u        /* an entry's buttons held, */
#define PAD_DPAD         0xF000u      /*   the d-pad's among them */
#define PAD_STICK_X      0x10u        /* its left stick, across */
#define PAD_STICK_Y      0x14u        /*   and up */
#define PAD_ANGLE        0x30u        /* the left stick's angle, 0x10000 a turn */
#define PAD_FLAGS        0x38u        /* a word of flags (the save menu's log shows its port's) */
#define PAD_PRESSED      0x00251EE8u  /* the buttons pressed this frame, the main pad's entry's, as the scene's own skip reads them */
#define GAME_PROGRESS    0x001EFFB0u  /* the progress object: the story flags, and the graffiti designs that are the player's */
#define FLAG_BANKS       4u           /* its flags: four banks of FLAG_BANK_BITS (flag_bank has where) */
#define FLAG_BANK_BITS   0x200u
#define FLAG_BANK(c)     ((c) & 7u)              /* a condition word (sub_00039B50 tests one, sub_00039BE0 */
#define FLAG_INDEX(c)    (((c) >> 3) & 0xFFFFu)  /* sets one): its bank, its flag, and the value it tests */
#define FLAG_VALUE(c)    (((c) >> 19) & 1u)      /* for or sets */

#define FLOW_PC           0x2B0u   /*   the setup command it has got to, */
#define FLOW_SCRIPT       0x1040u  /*   -> the mission's script (SOUL_FLOW_SCRIPT) */

#define MS_SETUP          0x174u   /* the mission's script: its setup commands, */
#define MS_SETUP_COUNT    0x178u
#define MS_TRIGGERS       0x17Cu   /*   its triggers, */
#define MS_TRIGGER_COUNT  0x180u

#define TRIGGER_SIZE      0x54u    /* a command or trigger: tests (a pointer, a count), flags to set (the same), the op and its parameters */
#define TRIGGER_TESTS_MOST 16u

#define D3D_DEVICE         0x0019DCE0u /* the pointer to D3D's device */

void photo_frame(uint32_t gm);

void rg_sheet(uint32_t sheet);

#define POSER            0x0005F0F0u  /* sub_0005F0F0, the poser: the snapshot's default */
#define POSE_SAMPLER     0x0005E7B0u  /* sub_0005E7B0 */
#define MOTION_BLENDER   0x0005EC20u  /* sub_0005EC20 */

void jsrf_cam_counts(void);

/* The game's letting go of the display set, held back while it loaded for
 * the skip prompt's A: done before the game asks about the set again (the
 * prompt's A, below). */
void disp_let_go_held(const char *where);

void preview_skip(uint32_t runner);  /* Skip cutscenes: a rival's preview */

#define ZONE_PLANES      6
#define ZONE_NORMALS     0x48u        /* a zone: ZONE_PLANES points, then their normals */

int prompt_device(uint32_t dev, uint32_t slot, uint32_t ra, int nargs, const uint32_t *args);

void soul_draw(uint32_t pass);
void mark_draw(void);

uint32_t disp_models(void);
void prompt_view(float *focal, float *tall, uint32_t view[4]);

int text_line_now(void);

#define SCENE_CLASS      0x001C4BA8u  /* the scene's class (its vtable) */

#define SCENE_ACTOR      0x1DDDu      /* the scene's slot in the game manager */

#define FONT_ACTOR       0x1166u      /* the font's slot in the game manager */
#define FONT_PEN_X       0x0004B118u  /* the font's pen, after a draw at once: its x */
#define FONT_SPACING     1.1f         /* the font call's third argument, as every menu label passes */
#define PROMPT_FONT_RA   0x0010057Fu  /* a HUD piece's font call's return: the score's */
#define PROMPT_SCRATCH   32u          /* below the stack: a piece's text */

#define DISP_ACTOR        7u          /* the display set's holder, in the game manager */
#define DISP_SET          0x15FCu     /* its loaded set (sub_00034850): */
#define DISP_MODELS       0x10u       /*   type 1, by id */
#define DISP_ANIMS        0x18u       /*   type 2, by id */
#define DISP_GROUP        10u         /* the set's number in the holder's tables (0x1EC068 and on) */
#define DISP_BUSY         0x44u       /* the holder is serving a command (sub_00025680) */
#define DISP_SERVING      0x48u       /* ... which (the group), and +0x4C its word */

void photo_draw(void);

#define CAM_FOLLOWS        0x024u      /* the character it follows (sub_00011BD0) */

#define CAM_READ           0x240u      /* as much of a camera as is read */
#define CHR_READ           0x1000u     /* and of a character, */
#define DRV_READ           0x1000u     /*   and of a player manager */

#define CHR_DRIVER         0x024u      /* the player manager that built it (sub_00011BD0) */
#define DRV_CLASS          0x001CD570u /* the player manager's class (sub_000A6980) */
#define DRV_PAD            0x8ACu      /* its pad: a port 0 to 3, DRV_MAIN_PAD, or DRV_NO_PAD (sub_000A8370) */

#define DRV_NO_PAD         0xFFFFFFFFu

#define CHR_TURN           0xCC0u      /* its turn on the ground, 0x10000 a turn: +z to (sin, cos) (sub_000A32B0) */
#define CAM_HEADING        0x228u      /* the heading the controls follow, 0x10000 a turn (sub_000A28B0 sets it) */
#define CAM_HELD_HEADING   0x234u      /* the heading kept when a mode is switched to (sub_000A58E0) */
#define CAM_HOLDS          0x238u      /* set while the controls follow that kept heading */

/* For each pad port, the player manager its keys steer for, its skater's
 * camera and the skater, as the camera update last saw them (sub_000A5070),
 * and when: for the manager's update (sub_000A76E0). */
struct KeysCamera { uint32_t drv, cam, who; double at; };

/* Shared between the units since the split. */
extern ptrdiff_t g_xbox_mem_offset;
recomp_func_t recomp_lookup_manual(uint32_t xbox_va);
extern void mcpx_apu_music_watchdog(int count);
uint32_t adx_word(uint32_t va);
extern float s_player_pos[3];
extern uint32_t s_player_va;
extern unsigned s_game_frames;
extern int s_auto_n;
extern volatile uint32_t s_cam_mode_now;
void teleport_step(float *chw);
extern void nv2a_gl_trace_frames(int n);
extern uint32_t nv2a_gl_flips(void);
void test_hooks_step(uint8_t *ch);
uint32_t *game_random(void);
extern RECOMP_TLS int s_game_thread;
void mission_hook(const char *what);
uint32_t guest_call(void (*fn)(void), uint32_t ra, int nargs, const uint32_t *args, double *st0);
uint32_t guest_call_cdecl(void (*fn)(void), uint32_t ra, int nargs, const uint32_t *args);
void mission_at_step(void);
extern uint32_t s_cam_dev;
extern int s_wide_applied;
extern float s_wide_squeeze_applied;
extern float nv2a_wide_squeeze(void);
extern int nv2a_wide_scene(void);
extern void nv2a_set_wide_scene(int on);
void wide_reapply_step(void);
void save_menu_open_step(void);
int flag_word(uint32_t progress, uint32_t cond, uint32_t *addr, uint32_t *bit);
int flag_holds(uint32_t cond);
extern int nv2a_pb_wait_fence(uint32_t va, uint32_t top, uint32_t time);
extern unsigned s_loop_passes;
void sub_00030490(void);
extern int xbox_HeapIsFreeSpace(uint32_t xbox_va);
void auto_step(const float *camf, const float *chf);
extern void mcpx_apu_dsp_ack_add(uint32_t addr);
void jsrf_snap_write(const char *dir, const char *name, uint32_t va, uint32_t phase, uint32_t flip, uint32_t idx);
extern double jsrf_t0;
int jsrf_snap_begin(uint32_t va);
void jsrf_snap_end(uint32_t va);
int evt_on(void);
void jsrf_evt_char(uint32_t self);
void sub_000256A0(void);
void sub_000256C0(void);
int wide_proj(void);
void sub_00153EC0(void);
void sub_00153A90(void);
void wide_haze_corners(const char *who);
uint32_t d3d_make_space(void);
int wide_hud_begin(int piece);
void wide_hud_end(int piece, int marked);
int wide_menu_mark(unsigned piece, int side);
void wide_menu_unmark(unsigned piece, int marked);
void sub_00047690(void);
extern void sub_000131F0_gen(void);
extern float s_prompt_width[CUTSCENE_SKIP_PIECES];
extern int s_prompt_logged;
extern int s_prompt_no_font;
uint32_t disp_holder(void);
void sub_00025740(void);
void sub_0003D610(void);
int cam_pad_steered(const uint8_t *m, uint32_t cam, int say);
extern struct KeysCamera s_keys_cam[4];
void sub_001BAA50(void);

#endif /* OVERRIDES_H */
