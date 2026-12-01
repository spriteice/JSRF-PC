/* The game's flow: missions, the save menu and its storage records, the
 * flow's per-frame step, the intro, a start at a mission, the player spawner,
 * and the game's resource loads, checked. Moved from port/recomp_manual.c as
 * it was. */

#include "overrides.h"
#include "draw_distance.h"
#include "resource_load.h"
#include "intro.h"
#include "missions.h"
#include "playback.h"
#include "soul_indicator.h"
#include "pad.h"
#include "widescreen_menus.h"

/* ---- missions -------------------------------------------------------------
 * sub_00030490 / sub_00030690 queue the load of mission file .bin / .dat for
 * the id in their one argument: high 16 bits and low 16 bits, two decimal
 * digits each (0x00010001 is mssn0101, the tutorial; 0x00010060 is mssn0196,
 * what follows it). Every request is logged once per id.
 * JSRF_MISSION="101:196@20" (test only): from 20 s on, a request for 0101 is
 * turned into one for 0196 -- straight to the end of the tutorial. Up to four
 * pairs, comma-separated, share the time: "0x10001:0x200FA,0x10064:0x200FA@45"
 * sends New Game's tutorial and Load Game's garage alike to 99th Street.
 * Each request, as it goes on, is an anchor for input playback
 * (port/playback.c), as are the stage the flow asks for and a cutscene's
 * start and end, below: with the game's random generator, which playback
 * keeps there and puts back. */
#define GAME_RANDOM 0x0022E58Cu  /* the game's random generator: seed * 0x55 + 0x7F, drawn by
                                  * sub_0014C2B0 and sub_0014C2D0, seeded 0x416C at 0x00012335 */
uint32_t *game_random(void) { return (uint32_t *)((uint8_t *)g_xbox_mem_offset + GAME_RANDOM); }

/* Each draw from it, counted for playback's checks (port/playback.c): on
 * the game's own thread, the one that runs the main loop's passes
 * (sub_00013A80 marks it), or another, and where it returns to. Phase 0
 * found it drawn a number of times that follows the host's time; this says
 * where. */
RECOMP_TLS int s_game_thread;
extern void sub_0014C2B0_gen(void);
void sub_0014C2B0(void)
{
    playback_drawn(s_game_thread, *(uint32_t *)((uint8_t *)g_xbox_mem_offset + g_esp));
    sub_0014C2B0_gen();
}
extern void sub_0014C2D0_gen(void);
void sub_0014C2D0(void)
{
    playback_drawn(s_game_thread, *(uint32_t *)((uint8_t *)g_xbox_mem_offset + g_esp));
    sub_0014C2D0_gen();
}
static uint32_t s_mission_mgr;   /* the object whose vtable requests missions */
#define MSSN_ID_LOWEST   0x10000u  /* chapter 1's first: an id is (chapter << 16) | number */
#define MSSN_MMNN        100       /* a smaller value is the chapter and number as mmnn */
#define MSSN_PAIRS       4         /* the redirections JSRF_MISSION may give */
#define MSSN_SAID        32        /* the requests said, each once */
#define MSSN_STACK_WORDS 64        /* the guest stack's words read for the request's callers */
#define MSSN_CALLERS     8         /* the callers shown: the game's own, below the CRI library */
void mission_hook(const char *what)
{
    static int init; static uint32_t from[MSSN_PAIRS], to[MSSN_PAIRS]; static double after; static int npairs;
    static uint32_t said[MSSN_SAID]; static int nsaid;
    uint32_t *arg = (uint32_t *)((uint8_t *)g_xbox_mem_offset + g_esp + 4);
    uint32_t id = *arg; int i, seen = 0;
    if (!init) {
        const char *e = sw_text(SW_JSRF_MISSION); unsigned a, b; double t = 0;
        const char *at = e ? strchr(e, '@') : NULL;
        init = 1;
        /* An id is (chapter << 16) | number and the file is named after
         * the number modulo 100: 0x000100C4 (196) loads mssn0196, the scene
         * after the tutorial, and 0x00010064 (100) mssn0100, the garage.
         * "101:196" therefore meant 0x00010060, the right files under the
         * wrong number, and the game hung on "Now Loading". Values of
         * 0x10000 and up are taken as ids: JSRF_MISSION="0x10001:0x100C4". */
        if (at) t = atof(at + 1);
        while (e && npairs < MSSN_PAIRS && sscanf(e, "%i:%i", (int *)&a, (int *)&b) == 2) {
            from[npairs] = a >= MSSN_ID_LOWEST ? a : ((a / MSSN_MMNN) << 16) | (a % MSSN_MMNN);
            to[npairs]   = b >= MSSN_ID_LOWEST ? b : ((b / MSSN_MMNN) << 16) | (b % MSSN_MMNN);
            npairs++;
            e = strchr(e, ',');
            if (!e || (at && e > at)) break;
            e++;
        }
        after = t;
    }
    for (i = 0; i < nsaid; i++) if (said[i] == (id ^ (what[0] << 24))) seen = 1;
    if (!seen && nsaid < MSSN_SAID) {
        uint32_t caller[MSSN_STACK_WORDS];
        int k, shown = 0, n = xbox_guest_callers(g_esp, 0, MSSN_STACK_WORDS, caller, NULL, MSSN_STACK_WORDS);
        said[nsaid++] = id ^ (what[0] << 24);
        recomp_log("[MISSION] t=%.1f %s request mssn%02u%02u (id %08X) mgr %08X from",
                pad_now(), what, id >> 16, id & 0xFFFF, id, g_ecx);
        for (k = 0; k < n && shown < MSSN_CALLERS; k++)
            if (caller[k] < CRI_LIBRARY) { recomp_log(" %08X", caller[k]); shown++; }
        recomp_log("\n");
    }
    if (what[0] == '.' && what[1] == 'b') s_mission_mgr = g_ecx;
    for (i = 0; i < npairs; i++)
        if (id == from[i] && pad_now() >= after) {
            recomp_log("[MISSION] t=%.1f %s: redirecting mssn%02u%02u -> mssn%02u%02u\n",
                    pad_now(), what, from[i] >> 16, from[i] & 0xFFFF, to[i] >> 16, to[i] & 0xFFFF);
            *arg = to[i];
            break;
        }
    playback_anchor(what[1] == 'b' ? PLAYBACK_MISSION_BIN : PLAYBACK_MISSION_DAT, *arg, game_random());
}
/* ---- sub_00046FD0: fill in one storage device's record for the save menu.
 * [SAVE] says what the menu is told about the hard disk. */
#define SAVE_SLOT_HDD    8u      /* the hard disk's slot */
#define REC_PRESENT      0x00u   /* a device's record: whether it is there, */
#define REC_UNKNOWN      0x04u   /*   a word whose meaning isn't known, */
#define REC_ROOM         0x08u   /*   room for a save, */
#define REC_SAVE         0x0Cu   /*   the existing save's info, 0 none, */
#define REC_UNKNOWN_HALF 0x10u   /*   and a halfword whose meaning isn't known */
#define SAVE_SAID_MOST   24
extern void sub_00046FD0_gen(void);
void sub_00046FD0(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t slot = *(uint32_t *)(m + g_esp + 4), rec = *(uint32_t *)(m + g_esp + 8);
    sub_00046FD0_gen();
    if (slot == SAVE_SLOT_HDD && rec) {
        static int n;
        if (n++ < SAVE_SAID_MOST)
            recomp_log("[SAVE] t=%.1f hard disk record %08X: present %u, %u, room %u, save %d, %04X\n",
                    pad_now(), rec, *(uint32_t *)(m + rec + REC_PRESENT), *(uint32_t *)(m + rec + REC_UNKNOWN),
                    *(uint32_t *)(m + rec + REC_ROOM), (int)*(uint32_t *)(m + rec + REC_SAVE),
                    *(uint16_t *)(m + rec + REC_UNKNOWN_HALF));
    }
}
/* ---- the save menu (test only) ------------------------------------------
 *
 * sub_000681C0(mode, records) opens it: mode 0 saves, 1 loads; records is an
 * optional copy of the nine storage-device records (sub_00047080). The menu
 * object's state machine is sub_00067E90, before which its fields are named.
 *
 * JSRF_OPEN_SAVE=t opens it (save mode) at t seconds, from the camera update,
 * so a test can reach it without playing to the garage. [SAVEMENU] logs every
 * change of what the menu is doing. */

extern void sub_000681C0(void);
extern void sub_00030490(void);
#define MISSION_ASK_RA   0x00030490u  /* the request's return address: its own, as no call of the game's is copied */
#define SAVEMENU_OPEN_RA 0x0007D25Au  /* after the game's own call of sub_000681C0 */
void mission_at_step(void)
{
    static int state = -1; static double t; static uint32_t id;
    if (state < 0) {
        const char *e = sw_text(SW_JSRF_MISSION_AT); int v = 0;
        state = (e && sscanf(e, "%lf:%i", &t, &v) == 2) ? 1 : 0; id = (uint32_t)v;
    }
    if (state != 1 || pad_now() < t || !s_mission_mgr) return;
    state = 2;
    recomp_log("[MISSION] t=%.1f asking mgr %08X for mission %08X\n", pad_now(), s_mission_mgr, id);
    { uint32_t sv_ecx = g_ecx; uint32_t a[1]; a[0] = id;
      g_ecx = s_mission_mgr;
      { uint32_t r = guest_call_cdecl(sub_00030490, MISSION_ASK_RA, 1, a);
        g_ecx = sv_ecx;
        recomp_log("[MISSION] request returned %u\n", r); } }
}
/* JSRF_OPEN_SAVE="t[:mode]" (test only): open the save menu at t seconds;
 * mode 1 opens it to LOAD, which is how a test gets a player's saved
 * progress into a run that started with New Game. */
/* Display > Aspect ratio changed in play (widescreen on or off, or another
 * wide shape): the title sets its camera once, at startup, so the
 * projection and the culling planes are recomputed here -- the same two
 * calls SetCamera makes, on the device it made them on -- the frame after
 * the choice changes. */
uint32_t s_cam_dev;      /* the device the camera was last set on */
#define DEV_CHECKED      0x60u  /* the device's bytes checked to be in memory before the re-set uses it */
int s_wide_applied = -1; /* the mode it was set for */
float s_wide_squeeze_applied;   /* and the squeeze, when widened */
extern int nv2a_widescreen(void);
extern float nv2a_wide_squeeze(void);
extern int nv2a_wide_scene(void);
extern void nv2a_set_wide_scene(int on);
extern void sub_00153A90(void);
extern void sub_00153EC0(void);
void wide_reapply_step(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t sv_eax, sv_ecx, sv_edx;
    /* JSRF_WIDE_AT=<t> (test only): flip the mode at time t, as the menu would. */
    { static int st = -1; static double t;
      if (st < 0) { const char *e = sw_text(SW_JSRF_WIDE_AT);
                    st = (e && sscanf(e, "%lf", &t) == 1) ? 1 : 0; }
      if (st == 1 && pad_now() >= t) {
          extern void nv2a_set_widescreen(int on);
          st = 2;
          nv2a_set_widescreen(!nv2a_widescreen());
          recomp_log("[WIDE] t=%.1f JSRF_WIDE_AT: widescreen %s\n", pad_now(),
                  nv2a_widescreen() ? "on" : "off");
      } }
    if (!s_cam_dev || s_wide_applied < 0) return;
    if (s_wide_applied == nv2a_wide_scene()
     && (!s_wide_applied || s_wide_squeeze_applied == nv2a_wide_squeeze())) return;
    /* Only on the device the camera was set on, and only while it is still
     * one: DEV_CLASS. */
    if (!xbox_guest_span(s_cam_dev, DEV_CHECKED)
     || *(uint32_t *)(m + s_cam_dev) != DEV_CLASS) { s_cam_dev = 0; return; }
    sv_eax = g_eax; sv_ecx = g_ecx; sv_edx = g_edx;
    g_esp -= 4; *(uint32_t *)(m + g_esp) = 0;   /* each callee's ret pops it */
    g_ecx = s_cam_dev;
    sub_00153A90();
    g_esp -= 4; *(uint32_t *)(m + g_esp) = 0;
    g_ecx = s_cam_dev;
    sub_00153EC0();
    g_eax = sv_eax; g_ecx = sv_ecx; g_edx = sv_edx;
    if (nv2a_wide_scene())
        recomp_log("[WIDE] t=%.1f camera re-set for widescreen (squeeze %.3f)\n",
                pad_now(), (double)nv2a_wide_squeeze());
    else
        recomp_log("[WIDE] t=%.1f camera re-set for 4:3\n", pad_now());
}

void save_menu_open_step(void)
{
    static int state = -1; static double t; static int mode;
    if (state < 0) {
        const char *e = sw_text(SW_JSRF_OPEN_SAVE);
        state = e ? 1 : 0; t = e ? atof(e) : 0;
        mode = (e && strchr(e, ':')) ? atoi(strchr(e, ':') + 1) : 0;
    }
    if (state != 1 || pad_now() < t) return;
    state = 2;
    { uint32_t a[2]; a[0] = (uint32_t)mode; a[1] = 0;
      recomp_log("[SAVEMENU] t=%.1f opening the save menu (mode %d)\n", pad_now(), mode);
      guest_call_cdecl(sub_000681C0, SAVEMENU_OPEN_RA, 2, a); }
}
#define SMENU_STATE      0x98u   /* the save menu (sub_00067E90's this): its state, */
#define SMENU_MODE       0xA4u   /*   0 save, 1 load, */
#define SMENU_COLUMN     0xA8u   /*   the active column: 0 device, 1 slot, 2 confirm, */
#define SMENU_READY      0x334u
#define SMENU_COLUMNS    0x33Cu  /*   -> each column's selection, at: */
#define SMCOL_DEVICE     0x08u
#define SMCOL_SLOT       0x18u
#define SMCOL_CONFIRM    0x28u
#define SMENU_ITEMS      0x340u  /*   -> the device items, 32 bytes each (item 0 the hard disk), */
#define SMITEM_ON        0x08u   /*     each enabled or not, */
#define SMENU_HDD        0x5CCu  /*   the hard disk's record (REC_), */
#define SMENU_BUFFER     0x678u  /*   the save buffer, */
#define SMENU_NEW        0x6B8u  /*   1 for a new save */
#define SMENU_SIZE       0x6C0u
#define SMENU_SAID_MOST  400
extern void sub_00067E90_gen(void);
void sub_00067E90(void)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t o = g_ecx;
    static uint32_t last[16]; static int n;
    sub_00067E90_gen();
    if (xbox_guest_span(o, SMENU_SIZE) && n < SMENU_SAID_MOST) {
        uint32_t tab = *(uint32_t *)(m + o + SMENU_COLUMNS), items = *(uint32_t *)(m + o + SMENU_ITEMS);
        uint32_t v[16] = {0};
        v[0] = *(uint32_t *)(m + o + SMENU_STATE); v[1] = *(uint32_t *)(m + o + SMENU_MODE);
        v[2] = *(uint32_t *)(m + o + SMENU_COLUMN);
        if (xbox_guest_span(tab, SMCOL_CONFIRM + 4u)) {
            v[3] = *(uint32_t *)(m + tab + SMCOL_DEVICE); v[4] = *(uint32_t *)(m + tab + SMCOL_SLOT);
            v[5] = *(uint32_t *)(m + tab + SMCOL_CONFIRM);
        }
        if (xbox_guest_span(items, SMITEM_ON + 4u)) v[6] = *(uint32_t *)(m + items + SMITEM_ON);
        v[7] = *(uint32_t *)(m + o + SMENU_HDD + REC_ROOM); v[8] = *(uint32_t *)(m + o + SMENU_HDD + REC_SAVE);
        v[9] = *(uint32_t *)(m + o + SMENU_BUFFER); v[10] = *(uint32_t *)(m + o + SMENU_NEW);
        v[11] = *(uint32_t *)(m + PAD_PRESSED); v[12] = *(uint32_t *)(m + GAME_MAIN_PORT);
        v[13] = *(uint32_t *)(m + PAD_TABLE + PAD_FLAGS + (*(uint32_t *)(m + GAME_MAIN_PORT) & 3) * PAD_ENTRY_SIZE);
        v[14] = *(uint32_t *)(m + o + SMENU_READY);
        if (memcmp(v, last, sizeof v)) {
            memcpy(last, v, sizeof v); n++;
            recomp_log("[SAVEMENU] t=%.1f obj %08X state %u mode %u col %u sel %d/%d/%d hdd-item-on %u "
                    "room %u save %d buf %08X new %u | pressed %08X port %u portflag %08X ready %u\n",
                    pad_now(), o, v[0], v[1], v[2], (int)v[3], (int)v[4], (int)v[5], v[6], v[7], (int)v[8],
                    v[9], v[10], v[11], v[12], v[13], v[14]);
        }
    }
}

/* ---- sub_00051FC0: the game flow's per-frame step (test only) -------------
 *
 * The flow object runs the mission sequence: +0x58 the mission id, +0x5C a
 * state indexing the step table at 0x1F9888 (0 asks for the mission file,
 * 1 waits for it, and so on). JSRF_FLOW_LOG=1 (Developer > Logging): a
 * [FLOW] line for every state change, with the mission's id.
 * JSRF_FLOW_GOTO="t:id" sets the id and state 0 at t seconds -- how a test
 * gets to a later mission without playing the ones before it; it turns the
 * [FLOW] lines on too. */
#define FLOW_NEXT_CHAPTER 0x4Cu    /* the flow object (sub_00051FC0's this): the next mission's chapter */
#define FLOW_NEXT_NUMBER  0x54u    /*   and number, */
#define FLOW_MISSION      0x58u    /*   its mission, chapter << 16 | number (SOUL_FLOW_MISSION), */
#define FLOW_STATE        0x5Cu    /*   its state (SOUL_FLOW_STATE), */
#define FLOW_SIZE         0x1100u
#define FLOW_SETUP        14u      /* the states: the mission's setup commands, */
#define FLOW_PLAYING      15u      /*   the mission under way, its triggers read each frame, */
#define FLOW_EVENT_DONE   19u      /*   an event ended, its flags set, */
#define FLOW_NEXT         93u      /*   the next flow made, and handed over to once it has loaded, */
#define FLOW_HANDING_OVER 94u      /*   and the handing over */
#define MISSION_TITLE     0x5Au    /* the title's mission: the opening, the attract demo and its menu */
#define MS_READ           0x200u   /*   no more of it read than this */
#define MSCRIPT_MOST      400u     /* commands or triggers listed */
#define GMVAR_SPEC        256      /* JSRF_GMVAR_SET's list, kept */
/* The story flags: where a bank of them is in the progress object, the word
 * and bit a condition word names (0 when it names no flag in the guest's
 * memory), and whether the condition holds now (-1 when it names none). */
static uint32_t flag_bank(uint32_t progress, uint32_t bank)
{
    static const uint32_t at[FLAG_BANKS] = { 0x6A14u, 0x18u, 0x58u, 0x98u };
    return progress + at[bank];
}
int flag_word(uint32_t progress, uint32_t cond, uint32_t *addr, uint32_t *bit)
{
    uint32_t bank = FLAG_BANK(cond), idx = FLAG_INDEX(cond);
    if (bank >= FLAG_BANKS || idx >= FLAG_BANK_BITS) return 0;
    *addr = flag_bank(progress, bank) + (idx >> 5) * 4u;
    *bit = idx & 31u;
    return xbox_guest_span(*addr, 4);
}
int flag_holds(uint32_t cond)
{
    uint32_t addr, bit;
    if (!flag_word(GAME_PROGRESS, cond, &addr, &bit)) return -1;
    return ((MEM32(addr) >> bit) & 1u) == FLAG_VALUE(cond);
}
/* JSRF_MSCRIPT_DUMP=<mission id> (test only): when that mission's flow first
 * reaches FLOW_SETUP and again at the first FLOW_PLAYING after a
 * FLOW_EVENT_DONE, list the setup commands and the per-frame triggers (MS_),
 * each a TRIGGER_SIZE entry. Each condition is shown with whether it holds
 * now (GAME_PROGRESS's flags). */
static void mscript_list(const char *what, uint32_t base, uint32_t n)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t i, k;
    if (n > MSCRIPT_MOST || !xbox_guest_span(base, n * TRIGGER_SIZE)) return;
    for (i = 0; i < n; i++) {
        const uint32_t *c = (const uint32_t *)(m + base + i * TRIGGER_SIZE);
        int all = 1;
        recomp_log("[MSCRIPT] %s #%u op %3u |", what, i, c[4]);
        for (k = 5; k < TRIGGER_SIZE / 4; k++) recomp_log(" %X", c[k]);
        recomp_log(" | if");
        if (c[1] <= TRIGGER_TESTS_MOST && xbox_guest_span(c[0], 4 * c[1]))
            for (k = 0; k < c[1]; k++) {
                uint32_t cv = *(uint32_t *)(m + c[0] + 4 * k);
                int r = flag_holds(cv);
                if (r != 1) all = 0;
                recomp_log(" %u:%03X=%u(%s)", FLAG_BANK(cv), FLAG_INDEX(cv), FLAG_VALUE(cv), r == 1 ? "y" : r == 0 ? "n" : "?");
            }
        recomp_log(" -> %s | set", all ? "TRUE" : "false");
        if (c[3] <= TRIGGER_TESTS_MOST && xbox_guest_span(c[2], 4 * c[3]))
            for (k = 0; k < c[3]; k++) {
                uint32_t cv = *(uint32_t *)(m + c[2] + 4 * k);
                recomp_log(" %u:%03X=%u", FLAG_BANK(cv), FLAG_INDEX(cv), FLAG_VALUE(cv));
            }
        recomp_log("\n");
    }
}
static void mscript_dump(uint32_t flow, uint32_t state)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t ms = *(uint32_t *)(m + flow + FLOW_SCRIPT), b;
    if (!xbox_guest_span(ms, MS_READ)) return;
    recomp_log("[MSCRIPT] ---- t=%.1f mission %08X state %u: %u setup commands (pc %u), %u triggers ----\n",
            pad_now(), *(uint32_t *)(m + flow + FLOW_MISSION), state, *(uint32_t *)(m + ms + MS_SETUP_COUNT),
            *(uint32_t *)(m + flow + FLOW_PC), *(uint32_t *)(m + ms + MS_TRIGGER_COUNT));
    for (b = 0; b < FLAG_BANKS; b++) {
        uint32_t at = flag_bank(GAME_PROGRESS, b);
        const uint32_t *w = (const uint32_t *)(m + at);
        int k;
        if (!xbox_guest_span(at, FLAG_BANK_BITS / 8)) continue;
        recomp_log("[MSCRIPT] flags bank %u:", b);
        for (k = 0; k < (int)(FLAG_BANK_BITS / 32); k++) recomp_log(" %08X", w[k]);
        recomp_log("\n");
    }
    mscript_list("setup", *(uint32_t *)(m + ms + MS_SETUP), *(uint32_t *)(m + ms + MS_SETUP_COUNT));
    mscript_list("trig", *(uint32_t *)(m + ms + MS_TRIGGERS), *(uint32_t *)(m + ms + MS_TRIGGER_COUNT));
}
/* What the flow last said about widescreen (-1 nothing yet: the boot logos,
 * widened, see jsrf_wide_boot). */
static int s_wide_scene_said = -1;
static int wide_log_on(void)
{
    return sw_given(SW_JSRF_WIDE_LOG);
}
/* The boot logos (SEGA, Smilebit, Dolby) are widened like the game: each is
 * an overlay on a cleared screen, so the logo keeps its shape and its
 * background fills the wide screen, where kept 4:3 it sat between black bars.
 * JSRF_WIDE_BOOT=0 keeps them 4:3. */
__attribute__((constructor)) static void jsrf_wide_boot(void)
{
    const char *v = sw_text(SW_JSRF_WIDE_BOOT);
    nv2a_set_wide_scene(v && v[0] == '0' ? 0 : 1);
}
/* Input playback's flow anchors (port/playback.h, playback_flow): each
 * flow's step, seen as the pass's step is about to run (after it, a flow
 * handing over may have let itself go); playback makes each change, and each
 * new flow, an anchor. Some steps wait on the sound manager: a step starts a
 * track (sub_00117350) and the next waits until the manager has it ready
 * (step 21 on its music slot, sub_001167F0; 27, 53, 69, 75, 79, 85 and 89 the
 * same), which it is once the track has decoded enough to play
 * (sub_00116C30), on the host's time, not the game's passes. So a play can
 * reach the step after a pass sooner or later than its recording did, and
 * the anchor lines the presses up with it again. */
static void flow_anchor(const uint8_t *m, uint32_t flow)
{
    if (!xbox_guest_span(flow, SOUL_FLOW_SIZE)) return;
    playback_flow(flow, *(const uint32_t *)(m + flow + SOUL_FLOW_MISSION),
                  *(const uint32_t *)(m + flow + SOUL_FLOW_STATE), game_random());
}
extern void sub_00051FC0_gen(void);
void sub_00051FC0(void)
{
    static int init = -1, log_on; static double t; static uint32_t id, last_state = 0xFFFFFFFFu;
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t flow = g_ecx;
    if (init < 0) {
        const char *e = sw_text(SW_JSRF_FLOW_GOTO); int v = 0;
        init = (e && sscanf(e, "%lf:%i", &t, &v) == 2) ? 1 : 0; id = (uint32_t)v;
        log_on = (init || sw_given(SW_JSRF_FLOW_LOG)) ? 1 : 0;
    }
    if (xbox_guest_span(flow, FLOW_SIZE)) {
        /* JSRF_GMVAR_SET="t:idx=val[,idx=val...]" (test only): write game
         * manager variables (GM_VARS) once, at t seconds. */
        { static int gs = -1; static double gt; static char spec[GMVAR_SPEC];
          if (gs < 0) {
              const char *e = sw_text(SW_JSRF_GMVAR_SET); const char *c;
              gs = 0;
              if (e && (c = strchr(e, ':')) != NULL) { gt = atof(e); snprintf(spec, sizeof spec, "%s", c + 1); gs = 1; }
          }
          if (gs == 1 && pad_now() >= gt) {
              uint32_t gm = *(uint32_t *)(m + GAME_MANAGER);
              char *p = spec;
              gs = 2;
              while (xbox_guest_span(gm, GM_VARS + 4u * GM_VAR_COUNT) && p && *p) {
                  char *end; uint32_t idx = (uint32_t)strtoul(p, &end, 0), val;
                  if (*end != '=') break;
                  val = (uint32_t)strtoul(end + 1, &end, 0);
                  if (idx < GM_VAR_COUNT) {
                      recomp_log("[GMVAR] t=%.1f var %03X: %08X -> %08X\n", pad_now(), idx,
                              *(uint32_t *)(m + gm + GM_VARS + 4u * idx), val);
                      *(uint32_t *)(m + gm + GM_VARS + 4u * idx) = val;
                  }
                  p = (*end == ',') ? end + 1 : NULL;
              }
          } }
        if (init == 1 && pad_now() >= t) {
            /* The way a mission ends: the next chapter and number set, and
             * FLOW_NEXT creates the next flow (task 0xA, 0x4E9B0) and hands
             * over to it once it has loaded. */
            init = 2;
            recomp_log("[FLOW] t=%.1f flow %08X: state %u mission %08X -> next %u/%u via state 93\n",
                    pad_now(), flow, *(uint32_t *)(m + flow + FLOW_STATE), *(uint32_t *)(m + flow + FLOW_MISSION),
                    id >> 16, id & 0xFFFF);
            *(uint32_t *)(m + flow + FLOW_NEXT_CHAPTER) = id >> 16;
            *(uint32_t *)(m + flow + FLOW_NEXT_NUMBER) = id & 0xFFFF;
            *(uint32_t *)(m + flow + FLOW_STATE) = FLOW_NEXT;
        }
        { static int ms_init = -1; static uint32_t ms_id; static uint32_t ms_done;
          uint32_t st = *(uint32_t *)(m + flow + FLOW_STATE);
          if (ms_init < 0) { const char *e = sw_text(SW_JSRF_MSCRIPT_DUMP); ms_init = e ? 1 : 0; ms_id = e ? (uint32_t)strtoul(e, NULL, 0) : 0; }
          /* at FLOW_SETUP before the setup runs, and at the first
           * FLOW_PLAYING after a FLOW_EVENT_DONE -- once the event's own
           * flags have been set */
          if (ms_init && *(uint32_t *)(m + flow + FLOW_MISSION) == ms_id) {
              if (st == FLOW_EVENT_DONE) ms_done |= 2;
              if ((st == FLOW_SETUP && !(ms_done & 1)) || (st == FLOW_PLAYING && (ms_done & 6) == 2)) {
                  ms_done |= st == FLOW_SETUP ? 1 : 4;
                  mscript_dump(flow, st);
              }
          } }
        /* Widescreen by scene: every mission is widened, the title
         * (MISSION_TITLE, the opening, the attract demo and its menu) from its first
         * frame. The title object's own draws -- its opening's giant logo and
         * bars, its logo and menus -- are a composition for a 4:3 screen that
         * parks its bars just past the 4:3 edges, so its bars go across
         * (widescreen_menus_title_bars, in every state but the city's) and
         * come in from the screen's edges, as the rest does with the widened
         * view, and the city behind them fills the sides.
         * JSRF_WIDE_TITLE=0 keeps the title 4:3, pillarboxed, until the title
         * object's first "please press start" (widescreen_menus_title_wide),
         * as test build menus5 had it. A flow handing over to the next one
         * (FLOW_NEXT, FLOW_HANDING_OVER) has no say. */
        { uint32_t mi = *(uint32_t *)(m + flow + FLOW_MISSION), st = *(uint32_t *)(m + flow + FLOW_STATE);
          if (st != FLOW_NEXT && st != FLOW_HANDING_OVER) {
              const char *v = sw_text(SW_JSRF_WIDE_TITLE);
              const int title_wide = v && v[0] == '0' ? 0 : 1;
              int want;
              want = (mi != MISSION_TITLE) || title_wide || widescreen_menus_title_wide(jsrf_now());
              if (want != s_wide_scene_said) {
                  s_wide_scene_said = want;
                  nv2a_set_wide_scene(want);
                  if (wide_log_on())
                      recomp_log("[WIDE] t=%.1f mission %08X: %s\n", pad_now(), mi,
                              want ? "widened" : "kept 4:3 (pillarboxed)");
              }
          } }
        if (log_on && *(uint32_t *)(m + flow + FLOW_STATE) != last_state) {
            last_state = *(uint32_t *)(m + flow + FLOW_STATE);
            recomp_log("[FLOW] t=%.1f state %u mission %08X\n", pad_now(), last_state,
                    *(uint32_t *)(m + flow + FLOW_MISSION));
        }
        /* Gameplay > Graffiti souls > Visual indicator: the mission's soul
         * challenge read at its setup, before the setup runs, and dropped
         * when the flow hands over to the next (port/soul_indicator.c). */
        soul_indicator_flow(m, xbox_guest_ram(), flow, jsrf_now());
    }
    flow_anchor(m, flow);
    sub_00051FC0_gen();
}

/* ---- the intro (port/intro.c) ---------------------------------------------
 * sub_0007E360 updates the task that shows the cards the game opens with --
 * four logos, then the graffiti disclaimer -- which sub_0007E7D0 makes in the
 * boot sequence. Its state (+0x98) goes three to a card (fading in, held,
 * fading out), then 15, done: the task ends, and the boot goes on to the
 * title screen. While the cards show, a task of their own (sub_0007E260)
 * loads the title's files ahead of it. The cards' end stops that task
 * (sub_0007E0E0, from their destructor), and the title asks for whatever is
 * not in yet itself, and waits for it: its own files at sub_0004F8E0, its
 * mission's in the game flow's steps (0x1F9888: sub_0004ABA0 on).
 *
 * With Gameplay > Skips > Skip intro on, the task is put at its end before
 * its first update, with the screen's fade black, as the disclaimer leaves
 * it: the game opens at the title's loading, and no card is drawn. A start
 * at a mission (port/missions.c) leaves the cards out the same way, whatever
 * Skip intro says. [INTRO] logs each card's steps, with the time and the
 * game frame. */
#define INTRO_STATE        0x098u  /* three to a card: in, held, out; then done */
#define INTRO_PER_CARD     3u
#define INTRO_DONE         15u
#define INTRO_FADE_BLACK   0xFF000000u  /* ARGB, for the screen's fade */
#define INTRO_FADE_SET_RA  0x0007E75Cu  /* its return address from the cards' constructor */
extern void sub_0007E360_gen(void);
extern void sub_00024600(void);   /* the screen's fade, to a colour at once (cdecl) */
void sub_0007E360(void)
{
    static const char *const step[INTRO_PER_CARD] = { "fading in", "held", "fading out" };
    static uint32_t said = 0xFFFFFFFFu;
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    uint32_t task = g_ecx, *t, now;
    if (!xbox_guest_span(task, INTRO_STATE + 4)) { sub_0007E360_gen(); return; }
    t = (uint32_t *)(uintptr_t)(m + task);
    if ((intro_skip() || missions_starting()) && t[INTRO_STATE / 4] != INTRO_DONE) {
        const uint32_t black = INTRO_FADE_BLACK;
        t[INTRO_STATE / 4] = INTRO_DONE;
        guest_call_cdecl(sub_00024600, INTRO_FADE_SET_RA, 1, &black);
        recomp_log("[INTRO] t=%.2f frame %u: skipped (%s)\n", pad_now(), s_game_frames,
                missions_starting() ? "a start at a mission" : "Gameplay > Skips > Skip intro");
    }
    sub_0007E360_gen();
    now = t[INTRO_STATE / 4];
    if (now != said && now <= INTRO_DONE) {
        if (now == INTRO_DONE)
            recomp_log("[INTRO] t=%.2f frame %u: done\n", pad_now(), s_game_frames);
        else
            recomp_log("[INTRO] t=%.2f frame %u: card %u of %u %s\n", pad_now(), s_game_frames,
                    now / INTRO_PER_CARD + 1, INTRO_DONE / INTRO_PER_CARD, step[now % INTRO_PER_CARD]);
    }
    said = now;
}

/* ---- the game flow, and a start at a mission (port/missions.c) -------------
 * sub_0007BDD0 is the update of the game's flow object (its state at +0x48
 * picks one of 64 functions from the table at 0x20D2B8), once a frame, from
 * the boot through the title to each chapter's missions. A start at a mission
 * (JSRF_START_MISSION) changes what follows the boot, a choice the game makes
 * in this function's states and nowhere else; missions_flow makes it, before
 * the game's own update. The game's code here is right, and so are the
 * recompiler and the runtime: this is a feature, not a fix.
 *
 * In place of the title (state 0xA), missions_flow makes that state's own
 * calls but the title's scene task through missions_title, in its order:
 * the entrances' reset (sub_0004EAF0, cdecl), the progress object's reset
 * and its table at +0x6F58 (sub_0003AED0 and sub_0003B3C0, thiscall on the
 * progress object), and the music's fade (sub_001165D0, cdecl, the fade's
 * length). Each is called with the return address its call in state 0xA's
 * function (0x7C160) has. */
#define FLOW_MUSIC_FADE          0x3Cu        /* state 0xA's fade, in frames */
#define FLOW_ENTRANCES_RA        0x0007C1BDu  /* after state 0xA's call of sub_0004EAF0 */
#define FLOW_PROGRESS_RESET_RA   0x0007C1FFu  /* ... of sub_0003AED0 */
#define FLOW_PROGRESS_TABLE_RA   0x0007C209u  /* ... of sub_0003B3C0 */
#define FLOW_MUSIC_FADE_RA       0x0007C210u  /* ... of sub_001165D0 */
extern void sub_0004EAF0(void);
extern void sub_0003AED0(void);
extern void sub_0003B3C0(void);
extern void sub_001165D0(void);
static void missions_title(void)
{
    const uint32_t fade = FLOW_MUSIC_FADE;
    const uint32_t sv_ecx = g_ecx;
    guest_call_cdecl(sub_0004EAF0, FLOW_ENTRANCES_RA, 0, NULL);
    g_ecx = GAME_PROGRESS;
    guest_call_cdecl(sub_0003AED0, FLOW_PROGRESS_RESET_RA, 0, NULL);
    guest_call_cdecl(sub_0003B3C0, FLOW_PROGRESS_TABLE_RA, 0, NULL);
    g_ecx = sv_ecx;
    guest_call_cdecl(sub_001165D0, FLOW_MUSIC_FADE_RA, 1, &fade);
}
extern void sub_0007BDD0_gen(void);
void sub_0007BDD0(void)
{
    missions_flow((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), g_ecx, missions_title, pad_now());
    sub_0007BDD0_gen();
}

/* ---- the player spawner (test only) --------------------------------------
 *
 * Task 0x1CD5C8's update (sub_000A8370) makes the players: for each of 32
 * slots it reads the game manager's variables (+0x7868 + 4*idx) -- 0x6D+i
 * the spawn request, 0x2D+i, 0x8D+i, 0xAD+i, 0xCD+i -- and the object table
 * (+0x98 + 4*idx) entry 0x0C+i; with a request and no object it builds a
 * player manager (sub_000A6980, vtable 0x1CD570, which builds the player,
 * vtable 0x1CCFF8), then clears 0x6D+i and 0x8D+i. JSRF_PLAYER_LOG=1 logs
 * those (and 0x0D+i, the slot's character: -1 and op 72 makes no player;
 * 0x14D+i) for the first four slots whenever one changes, and every player
 * manager made or destroyed -- to see whether a stage that comes up
 * without a player was never asked for one or lost it. */
#define GMV_SPAWN        0x6Du   /* the game manager's variables, a slot's from these on: its spawn request, */
#define GMV_SLOT_2D      0x2Du   /*   others the spawner reads, whose meaning isn't known, */
#define GMV_CHARACTER    0x0Du   /*   its character, */
#define GMV_SLOT_AD      0xADu
#define GMV_SLOT_14D     0x14Du
#define GMV_0B           0x0Bu   /* and one for every slot */
#define PLAYER_VARS      6       /* the variables logged, */
#define PLAYER_SLOT_VARS 5u      /*   the first five a slot's */
#define GM_ACTOR_PLAYER  0x0Cu   /* the game manager's actors: the first slot's player, the others' after it */
#define PLAYER_SLOTS_LOGGED 4u
#define PLAYER_GM_READ   0x8000u /* as much of the game manager as is read */
#define PLAYER_STACK_WORDS 157
#define PLAYER_CALLERS_SHOWN 10
static int player_log_on(void)
{
    return sw_given(SW_JSRF_PLAYER_LOG);
}
/* The game manager's variable store, sub_000127C0(idx, value) -- with
 * JSRF_PLAYER_LOG, name whoever writes a spawn request (0x6D..0x70). */
extern void sub_000127C0_gen(void);
void sub_000127C0(void)
{
    if (player_log_on()) {
        uint32_t idx = GARG(1);
        if (idx >= GMV_SPAWN && idx < GMV_SPAWN + PLAYER_SLOTS_LOGGED) {
            uint32_t caller[PLAYER_STACK_WORDS];
            int i, shown = 0, n = xbox_guest_callers(g_esp, 3, PLAYER_STACK_WORDS, caller, NULL, PLAYER_STACK_WORDS);
            recomp_log("[PLAYER] t=%.2f set var %03X = %08X from %08X; stack:", pad_now(), idx, GARG(2), GARG(0));
            for (i = 0; i < n && shown < PLAYER_CALLERS_SHOWN; i++)
                if (caller[i] < JSRF_TEXT_END) { recomp_log(" %08X", caller[i]); shown++; }
            recomp_log("\n");
        }
    }
    sub_000127C0_gen();
}
extern void sub_000A8370_gen(void);
void sub_000A8370(void)
{
    if (player_log_on()) {
        static uint32_t last[PLAYER_SLOTS_LOGGED][PLAYER_VARS + 1]; static int init;
        uint8_t *m = (uint8_t *)g_xbox_mem_offset;
        uint32_t gm = *(uint32_t *)(m + GAME_MANAGER), i, k;
        static const uint32_t var[PLAYER_VARS] = { GMV_SPAWN, GMV_SLOT_2D, GMV_CHARACTER, GMV_SLOT_AD, GMV_SLOT_14D, GMV_0B };
        if (!init) { init = 1; memset(last, 0xFF, sizeof last); }
        if (xbox_guest_span(gm, PLAYER_GM_READ))
            for (i = 0; i < PLAYER_SLOTS_LOGGED; i++) {
                uint32_t now[PLAYER_VARS + 1];
                for (k = 0; k < PLAYER_VARS; k++)
                    now[k] = *(uint32_t *)(m + gm + GM_VARS + 4u * (var[k] + (k < PLAYER_SLOT_VARS ? i : 0)));
                now[6] = *(uint32_t *)(m + gm + GM_ACTORS + 4u * (GM_ACTOR_PLAYER + i));
                if (memcmp(now, last[i], sizeof now)) {
                    recomp_log("[PLAYER] t=%.2f slot %u: req(6D) %08X 2D %08X char(0D) %08X AD %08X 14D %08X | obj(0C) %08X | var0B %08X\n",
                            pad_now(), i, now[0], now[1], now[2], now[3], now[4], now[6], now[5]);
                    memcpy(last[i], now, sizeof now);
                }
            }
    }
    sub_000A8370_gen();
}
extern void sub_000A6980_gen(void);
void sub_000A6980(void)
{
    if (player_log_on())
        recomp_log("[PLAYER] t=%.2f create manager %08X (args %08X %08X %08X %08X) from %08X\n",
                pad_now(), g_ecx, GARG(1), GARG(2), GARG(3), GARG(4), GARG(0));
    sub_000A6980_gen();
}
extern void sub_000A6110_gen(void);
void sub_000A6110(void)
{
    if (player_log_on())
        recomp_log("[PLAYER] t=%.2f destroy manager %08X from %08X\n", pad_now(), g_ecx, GARG(0));
    sub_000A6110_gen();
}

/* ---- the game's resource loads, checked (resource_load.c) -----------------
 * sub_00032C70, the character loader's step, releases a character's .dat and
 * can keep the pointer, which a character unload then releases again: after
 * the step, it is forgotten once its buffer is released. The graffiti cache
 * builder's four functions that release its file buffer keep the pointer
 * too, and its sheets' writes (sub_0002D8D0, sub_0002D950) release it again:
 * after each of the four, it is forgotten once released, and before each
 * write what was forgotten is logged. The hooks are on those functions, not
 * on the builder's step, as the step can give the guest lock up between a
 * release and its end. sub_0004AC80 and sub_0004ACB0, the flow's steps that
 * ask for its stage, are logged, and the stage handed to Far buildings. */
extern int xbox_HeapIsFreeSpace(uint32_t xbox_va);   /* released, or never handed out */
extern void sub_00032C70_gen(void);
extern void sub_0002DA70_gen(void);
extern void sub_0002D8D0_gen(void);
extern void sub_0002D950_gen(void);
extern void sub_0002D9D0_gen(void);
extern void sub_0004AC80_gen(void);
extern void sub_0004ACB0_gen(void);
void sub_00032C70(void)
{
    uint32_t mgr = g_ecx;
    sub_00032C70_gen();
    resource_load_char_step((uint8_t *)g_xbox_mem_offset, mgr, xbox_HeapIsFreeSpace, pad_now());
}
/* A texture copied into the sheet. */
void sub_0002DA70(void)
{
    uint32_t mgr = g_ecx;
    sub_0002DA70_gen();
    resource_load_graffiti_release((uint8_t *)g_xbox_mem_offset, mgr, xbox_HeapIsFreeSpace);
}
/* Sheet 0 written: first, for random graffiti, a texture of its own made of
 * it where the build is one of the other sets' (rg_sheet, below). */
void sub_0002D8D0(void)
{
    uint32_t mgr = g_ecx;
    resource_load_graffiti_sheet(0, pad_now());
    rg_sheet(0);
    sub_0002D8D0_gen();
    resource_load_graffiti_release((uint8_t *)g_xbox_mem_offset, mgr, xbox_HeapIsFreeSpace);
}
/* Sheet 1 written. */
void sub_0002D950(void)
{
    uint32_t mgr = g_ecx;
    resource_load_graffiti_sheet(1, pad_now());
    rg_sheet(1);
    sub_0002D950_gen();
    resource_load_graffiti_release((uint8_t *)g_xbox_mem_offset, mgr, xbox_HeapIsFreeSpace);
}
/* A ready-made sheet copied. */
void sub_0002D9D0(void)
{
    uint32_t mgr = g_ecx;
    sub_0002D9D0_gen();
    resource_load_graffiti_release((uint8_t *)g_xbox_mem_offset, mgr, xbox_HeapIsFreeSpace);
}
/* Each also tells Far buildings the stage asked for, which its rules for one
 * map know it by (draw_buildings_stage), and input playback, as an anchor. */
static void stage_asked(uint32_t stage)
{
    if (stage == RESOURCE_LOAD_NO_STAGE) return;
    draw_buildings_stage(stage);
    playback_anchor(PLAYBACK_STAGE, stage, game_random());
}
void sub_0004AC80(void)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t flow = g_ecx, state = resource_load_flow_state(m, flow);
    sub_0004AC80_gen();
    stage_asked(resource_load_stage_step(m, flow, state, pad_now()));
}
void sub_0004ACB0(void)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t flow = g_ecx, state = resource_load_flow_state(m, flow);
    sub_0004ACB0_gen();
    stage_asked(resource_load_stage_step(m, flow, state, pad_now()));
}

