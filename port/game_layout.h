/* Game object fields shared by the port and its manual overrides.
 * Offsets are in guest bytes. Each reader checks the extent it needs. */
#ifndef JSRF_GAME_LAYOUT_H
#define JSRF_GAME_LAYOUT_H

#include <stdint.h>

#define GAME_MANAGER         0x0022FCE0u /* the pointer to the game manager */
#define GM_ACTORS            0x98u       /* the game manager's actors, one pointer each */
#define GM_VARS              0x7868u     /* its variables, a word each (sub_000127C0 sets one) */
#define GM_VAR_COUNT         0x800u      /* the variables JSRF_GMVAR_SET may set */

#define TASK_CHILD           0x28u       /* a task's first child */
#define PROMPT_BUTTONS_A     0x69u       /* the A model in the display set */

#define SNDMGR_ADXT_MUSIC    0x68u       /* the music's two ADXTs: this word and the next */
#define SNDMGR_MUSIC_PLAYING 0x78u       /* bit 0: which of the music's two ADXTs plays */

#define GAME_PROGRESS        0x001EFFB0u /* story flags and graffiti designs */
#define PRG_FLAGS_CHAPTER    0x0018u     /* the flag banks: flag n at dword n >> 5, bit n & 31 */
#define PRG_FLAGS_GLOBAL     0x0058u
#define PRG_FLAGS_BANK3      0x0098u
#define PRG_SOULS_GOT        0x00F8u
#define FLAG_BANKS           4u          /* mission, chapter, global and notebook flags */
#define FLAG_BANK_BITS       0x200u
#define FLAG_BANK(c)     ((c) & 7u)              /* a condition word (sub_00039B50 tests one, sub_00039BE0 */
#define FLAG_INDEX(c)    (((c) >> 3) & 0xFFFFu)  /* sets one): its bank, its flag, and the value it tests */
#define FLAG_VALUE(c)    (((c) >> 19) & 1u)      /* for or sets */

static inline uint32_t flag_bank(uint32_t progress, uint32_t bank)
{
    static const uint32_t at[FLAG_BANKS] = { 0x6A14u, PRG_FLAGS_CHAPTER, PRG_FLAGS_GLOBAL, PRG_FLAGS_BANK3 };
    return progress + at[bank];
}

#define FLOW_NEXT_CHAPTER    0x4Cu       /* the flow object (sub_00051FC0's this): the next mission's chapter */
#define FLOW_NEXT_NUMBER     0x54u       /*   and number, */
#define FLOW_MISSION         0x58u       /*   its mission, chapter << 16 | number, */
#define FLOW_STATE           0x5Cu       /*   its state */
#define FLOW_COURSES         0x94u       /* -> the mission's courses, a pointer each */
#define FLOW_PC              0x2B0u      /*   the setup command it has got to, */
#define FLOW_SCRIPT          0x1040u     /*   -> the mission's script */
#define FLOW_SCRIPT_END      (FLOW_SCRIPT + 4u)
#define FLOW_SETUP           14u         /* the states: the mission's setup commands, */
#define FLOW_PLAYING         15u         /*   the mission under way, its triggers read each frame, */
#define FLOW_EVENT_DONE      19u         /*   an event ended, its flags set, */
#define FLOW_NEXT            93u         /*   the next flow made, and handed over to once it has loaded, */
#define FLOW_HANDING_OVER    94u         /*   and the handing over */

/* The mission script has a pointer and count for each list. */
#define MS_ENTRANCES         0x3Cu       /* the entrances: a pointer, then the count */
#define MS_COURSES           0xB4u       /* type 16: the courses (count at +4) */
#define MS_STARTS            0xE4u       /* the start table: pointers to places */
#define MS_SETUP             0x174u      /* the mission's script: its setup commands, */
#define MS_SETUP_COUNT       0x178u
#define MS_TRIGGERS          0x17Cu      /*   its triggers, */
#define MS_TRIGGER_COUNT     0x180u

#define TRIGGER_SIZE         0x54u       /* one setup command or trigger */
#define TRIGGER_IF           0x00u       /* -> its conditions, a flag word each; how many at +4 */
#define TRIGGER_SETS         0x08u       /* -> the flags it sets, a flag word each; how many at +0xC */
#define TRIGGER_OP           0x10u       /* its detector */
#define TRIGGER_ARGS         0x14u       /* the detector's arguments, a dword each */

#define SPOT_DESCS           0x002314B8u /* graffiti spot descriptors, one list per bucket */
#define SPOT_DESC_BUCKET     0xFFu       /* the low byte selects the bucket */
#define DESC_PART_COUNT      0x98u       /* the number of parts in a descriptor */
#define DESC_ID              0x9Cu       /* the spot's id */
#define DESC_NEXT            0x104u      /* -> the next in its bucket */

#define GAME_TEXTURES        0x00252790u /* the texture manager, a hash table */
#define RS_ZFUNC             0x0019E1C4u /* D3D's render states as the device has them now: ZFUNC, */
#define RS_ZWRITE            0x0019E1E0u /*   and ZWRITEENABLE */
#define MATRIX_STACK         0x00264C04u /* -> the game's matrix stack: +0 its top, a pointer to the matrix */
#define MATRIX_SIZE          64u         /* 4 x 4 floats */
#define FONT_PEN_X           0x0004B118u /* the font's pen, after a draw at once: its x */
#define FONT_PEN_Y           0x0004B11Cu /*   and y, the top of its line */

#endif
