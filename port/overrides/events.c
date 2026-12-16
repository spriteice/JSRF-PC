/* The game's events: talk events, the event manager's commands, the stage
 * script runner, the story flags and the triggers that read them, the talk
 * trigger and who opens a talk, the stage's blocking entries, and the zone
 * tests. Moved from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "missions.h"
#include "pad.h"

/* ---- talk events: which one starts, when, and from where --------------------
 *
 * sub_00038460 is the event manager's "start talk event N" (virtual, slot 8
 * of the table at 0x1EC068; thiscall, the event number as its one argument;
 * it records N at +0x1578 and the loader state machine at sub_00038890 then
 * reads TE<N>.bin). JSRF_TALK_LOG=1 (Developer > Logging, as are the
 * other JSRF_TALK_LOG lines below) prints every call with its return
 * address, so the code that decided to start a talk can be found. Added
 * 23 Sep: Gum's talk (TE002) starts the moment Corn's ends, with Beat still
 * 570 units away from her. */
#define EVM_TALK         0x1578u  /* the event manager: the talk event started, */
#define EVM_BUSY         0x238u   /*   set while an event command runs */
extern void sub_00038460_gen(void);
OVERRIDE(00038460)
{
    const int on = sw_given(SW_JSRF_TALK_LOG);
    if (on) {
        const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
        uint32_t cur = xbox_guest_span(g_ecx, EVM_TALK + 4u)
                     ? *(const uint32_t *)(m + g_ecx + EVM_TALK) : UINT32_MAX;
        recomp_log(RL_INFO, TALK, " t=%.1f flip %u: start talk event %u (was %u) this=%08X"
                " from %08X  stack %08X %08X %08X %08X %08X %08X\n",
                jsrf_now(), nv2a_gl_flips(), GARG(1), cur, g_ecx, GARG(0),
                GARG(2), GARG(3), GARG(4), GARG(5), GARG(6), GARG(8));
    }
    sub_00038460_gen();
}


/* ---- the event manager's command and query API ------------------------------
 *
 * sub_000256A0(cmd, arg) runs command <cmd> (table 0x1EC068, 33 entries; 8 is
 * "start talk event <arg>") on the event manager, and sub_000256C0(cmd, arg)
 * asks it question <cmd> (table 0x1EC178). The tutorial is plain code calling
 * these -- 52 command and 84 query call sites -- so logging them gives the
 * tutorial's script as it actually runs. JSRF_TALK_LOG=1 prints each
 * (call site, cmd, arg, result) the first time and whenever the result
 * changes: queries are polled every frame. */
static int ev_log_on(void)
{
    return sw_given(SW_JSRF_TALK_LOG);
}
#define HASH_GOLDEN32    2654435761u  /* 2^32 over the golden ratio: Knuth's multiplicative hash */
#define HASH_GOLDEN16    40503u       /* 2^16 over it */
#define HASH_PRIME       97u
#define EV_SEEN          512u         /* the calls remembered, a power of two */
#define EV_COMMAND       0x80000000u  /* a command's, not a question's */
static int ev_changed(uint32_t from, uint32_t cmd, uint32_t arg, uint32_t res)
{
    static struct { uint32_t from, cmd, arg, res; int used; } t[EV_SEEN];
    uint32_t h = (from * HASH_GOLDEN32 ^ cmd * HASH_GOLDEN16 ^ arg * HASH_PRIME) & (EV_SEEN - 1);
    int i;
    for (i = 0; i < (int)EV_SEEN; i++) {
        uint32_t k = (h + (uint32_t)i) & (EV_SEEN - 1);
        if (!t[k].used) {
            t[k].used = 1; t[k].from = from; t[k].cmd = cmd; t[k].arg = arg; t[k].res = res;
            return 1;
        }
        if (t[k].from == from && t[k].cmd == cmd && t[k].arg == arg) {
            if (t[k].res == res) return 0;
            t[k].res = res;
            return 1;
        }
    }
    return 1;
}
extern void sub_000256A0_gen(void);
OVERRIDE(000256A0)
{
    uint32_t from = GARG(0), cmd = GARG(1), arg = GARG(2);
    disp_let_go_held("before the game's command");
    sub_000256A0_gen();
    if (ev_log_on() && ev_changed(from, cmd | EV_COMMAND, arg, g_eax)) {
        recomp_log(RL_INFO, EVCMD, " t=%.2f flip %u cmd %u arg %u (0x%X) -> %u from %08X\n",
                jsrf_now(), nv2a_gl_flips(), cmd, arg, arg, g_eax, from);
    }
}
extern void sub_000256C0_gen(void);
OVERRIDE(000256C0)
{
    uint32_t from = GARG(0), cmd = GARG(1), arg = GARG(2);
    disp_let_go_held("before the game's question");
    sub_000256C0_gen();
    if (ev_log_on() && ev_changed(from, cmd, arg, g_eax)) {
        recomp_log(RL_INFO, EVQRY, " t=%.2f flip %u query %u arg %u (0x%X) -> %u from %08X\n",
                jsrf_now(), nv2a_gl_flips(), cmd, arg, arg, g_eax, from);
    }
}


/* ---- the stage script runner ------------------------------------------------
 *
 * sub_0005B3F0 (thiscall) walks the stage's script: header at this+0x1040,
 * entries at header+0x174 (0x54 bytes each), count at header+0x178, current
 * index at this+0x2B0. An entry runs only if its flag conditions hold
 * (entry[0] -> list, entry[1] = count; sub_00039B50 checks one flag), and
 * entry[4] is its opcode; 0x7E..0xEF are "blocking" and handed back to the
 * caller, the rest go to sub_000585E0 (which issues event commands).
 * JSRF_TALK_LOG=1 dumps the whole script once and logs every index change. */
#define MS_BLOCKING       0x18Cu  /* the mission's script: its blocking entries, */
#define MS_BLOCKING_COUNT 0x190u
#define FLOW_BLOCKING_AT  0xFB8u  /* the flow: the blocking entry it is at */
#define SCRIPT_DUMP_MOST  512u
#define LIST_DUMP_MOST    256u
#define TRIGGER_TESTS_SHOWN 12u
extern void sub_0005B3F0_gen(void);
OVERRIDE(0005B3F0)
{
    static uint32_t dumped_hdr;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t self = g_ecx, hdr = 0, before = 0, after;
    int on = ev_log_on() && xbox_guest_span(self, FLOW_SCRIPT_END);
    if (on) {
        hdr = *(const uint32_t *)(m + self + FLOW_SCRIPT);
        before = *(const uint32_t *)(m + self + FLOW_PC);
        if (xbox_guest_span(hdr, MS_SETUP_COUNT + 4u) && hdr != dumped_hdr) {
            uint32_t ents = *(const uint32_t *)(m + hdr + MS_SETUP);
            uint32_t n = *(const uint32_t *)(m + hdr + MS_SETUP_COUNT), i, k;
            dumped_hdr = hdr;
            recomp_log(RL_INFO, SCRIPT, " t=%.2f runner %08X header %08X: %u entries at %08X\n",
                    jsrf_now(), self, hdr, n, ents);
            for (i = 0; i < n && i < SCRIPT_DUMP_MOST && xbox_guest_span(ents, (i + 1) * TRIGGER_SIZE); i++) {
                const uint32_t *e = (const uint32_t *)(m + ents + i * TRIGGER_SIZE);
                char line[512]; int len = 0;
                len += snprintf(line + len, sizeof line - len, "[" RL_TAG_SCRIPT "]   #%-3u op %3u (0x%02X)", i, e[4], e[4]);
                for (k = 0; k < TRIGGER_SIZE / 4; k++)
                    len += snprintf(line + len, sizeof line - len, " %08X", e[k]);
                if (e[1] && e[1] < TRIGGER_TESTS_MOST && xbox_guest_span(e[0], e[1] * 4u)) {
                    len += snprintf(line + len, sizeof line - len, "  conds:");
                    for (k = 0; k < e[1]; k++)
                        len += snprintf(line + len, sizeof line - len, " %08X",
                                        *(const uint32_t *)(m + e[0] + k * 4u));
                }
                recomp_log_text(RL_INFO, SCRIPT, "%s\n", line);
            }
        }
    }
    /* Developer > Missions: player 1's place in the first mission a start
     * plays, as the game's own play would have kept it (missions.h). */
    missions_script((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), self, MISSIONS_BEFORE, pad_now());
    sub_0005B3F0_gen();
    missions_script((uint8_t *)g_xbox_mem_offset, xbox_guest_ram(), self, MISSIONS_AFTER, pad_now());
    if (on) {
        after = *(const uint32_t *)(m + self + FLOW_PC);
        if (after != before) {
            recomp_log(RL_INFO, SCRIPT, " t=%.2f flip %u index %u -> %u, returned %d\n",
                    jsrf_now(), nv2a_gl_flips(), before, after, (int32_t)g_eax);
        }
    }
}


/* ---- story flags and the triggers that read them ------------------------------
 *
 * The progress object (GAME_PROGRESS) keeps the flags, in FLAG_BANKS banks;
 * a condition word is FLAG_BANK, FLAG_INDEX and FLAG_VALUE. The event
 * triggers are TRIGGER_SIZE entries run every frame by sub_000585E0(list,
 * index): if all of the entry's conditions hold and the event manager is
 * idle, its opcode becomes an event command. JSRF_TALK_LOG=1 logs every flag
 * that changes (with the code that changed it) and every trigger that fires. */
extern void sub_00039BE0_gen(void);
OVERRIDE(00039BE0)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t fm = g_ecx, cond = GARG(1), from = GARG(0), a = 0, b = 0, was = 0, now;
    int ok = ev_log_on() && fm >= XBOX_GUEST_LOW && flag_word(fm, cond, &a, &b);
    if (ok) was = (*(const uint32_t *)(m + a) >> b) & 1u;
    sub_00039BE0_gen();
    if (ok) {
        now = (*(const uint32_t *)(m + a) >> b) & 1u;
        if (now != was) {
            recomp_log(RL_INFO, FLAG, " t=%.2f flip %u bank %u flag %u := %u (cond %08X) from %08X\n",
                    jsrf_now(), nv2a_gl_flips(), FLAG_BANK(cond), FLAG_INDEX(cond), now, cond, from);
        }
    }
}
#define TRIGGER_SEEN     1024u        /* the triggers remembered, a power of two */
/* A trigger entry's conditions and the flags it sets, added to a log line:
 * "; conds" and "; sets", each with up to TRIGGER_TESTS_SHOWN of its words
 * as [bank flag =value]. */
static int trigger_flags_text(char *line, int len, int size, const uint32_t *e)
{
    static const char *const part[2] = { "; conds", "; sets" };
    uint32_t k;
    int p;
    for (p = 0; p < 2; p++) {
        uint32_t at = e[2 * p], n = e[2 * p + 1];
        if (len < size) len += snprintf(line + len, (size_t)(size - len), "%s", part[p]);
        for (k = 0; k < n && k < TRIGGER_TESTS_SHOWN && xbox_guest_span(at, (k + 1) * 4u); k++) {
            uint32_t c = MEM32(at + k * 4u);
            if (len < size)
                len += snprintf(line + len, (size_t)(size - len), " [b%u f%u =%u]",
                                FLAG_BANK(c), FLAG_INDEX(c), FLAG_VALUE(c));
        }
    }
    return len;
}
extern void sub_000585E0_gen(void);
OVERRIDE(000585E0)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t self = g_ecx, list = GARG(1), idx = GARG(2), busy0 = 0, busy1;
    int on = ev_log_on() && xbox_guest_span(self, EVM_BUSY + 4u);
    if (on) busy0 = *(const uint32_t *)(m + self + EVM_BUSY);
    /* Every entry whose conditions have just become true -- whatever its
     * opcode, not only the ones that issue an event command. */
    if (on && xbox_guest_span(list, (idx + 1) * TRIGGER_SIZE)) {
        static struct { uint32_t list, idx; int held; } seen[TRIGGER_SEEN];
        const uint32_t *e = (const uint32_t *)(m + list + idx * TRIGGER_SIZE);
        uint32_t k, h, ok = 1;
        for (k = 0; k < e[1] && k < TRIGGER_TESTS_MOST; k++)
            if (!xbox_guest_span(e[0], (k + 1) * 4u) || flag_holds(MEM32(e[0] + k * 4u)) != 1) { ok = 0; break; }
        h = (list * HASH_GOLDEN32 ^ idx * HASH_PRIME) & (TRIGGER_SEEN - 1);
        for (k = 0; k < TRIGGER_SEEN; k++) {
            uint32_t j = (h + k) & (TRIGGER_SEEN - 1);
            if (!seen[j].list) { seen[j].list = list; seen[j].idx = idx; seen[j].held = 0; h = j; break; }
            if (seen[j].list == list && seen[j].idx == idx) { h = j; break; }
        }
        if (ok && !seen[h].held) {
            char line[640]; int len = 0;
            len += snprintf(line + len, sizeof line - len,
                            "[" RL_TAG_ENTRY "] t=%.2f flip %u list %08X #%u op %u (0x%X) args %08X %08X %08X %08X %08X %08X",
                            jsrf_now(), nv2a_gl_flips(), list, idx, e[4], e[4], e[5], e[6], e[7], e[8], e[9], e[10]);
            trigger_flags_text(line, len, (int)sizeof line, e);
            recomp_log_text(RL_INFO, ENTRY, "%s\n", line);
        }
        seen[h].held = (int)ok;
    }
    sub_000585E0_gen();
    if (!on) return;
    busy1 = *(const uint32_t *)(m + self + EVM_BUSY);
    if (!busy0 && busy1 && xbox_guest_span(list, (idx + 1) * TRIGGER_SIZE)) {
        const uint32_t *e = (const uint32_t *)(m + list + idx * TRIGGER_SIZE);
        char line[640]; int len;
        len = snprintf(line, sizeof line,
                       "[" RL_TAG_TRIGGER "] t=%.2f flip %u list %08X entry #%u op %u (0x%X) arg %u (0x%X) fired",
                       jsrf_now(), nv2a_gl_flips(), list, idx, e[4], e[4], e[5], e[5]);
        trigger_flags_text(line, len, (int)sizeof line, e);
        recomp_log_text(RL_INFO, TRIGGER, "%s\n", line);
    }
}


/* ---- the player's talk trigger ----------------------------------------------
 *
 * sub_00080BD0 is a character's per-frame update (this = the character; its
 * position is the vec3 at +0xCA4). When +0x308 is set it looks up the talk
 * point +0x2F8 in the event-scene registry (0x20C750) and opens the talk --
 * the "get close to her and pull the Right Trigger" path. JSRF_TALK_LOG=1
 * logs every change of those fields, per character, with the position. */
#define CHR_TALK_ASKED   0x308u   /* a character: set, it asks for a talk, */
#define CHR_TALK_POINT   0x2F8u   /*   the talk point it asks for, */
#define CHR_TALK_2DC     0x2DCu   /*   and two words beside them whose meaning isn't known */
#define CHR_TALK_2E0     0x2E0u
#define TALKPT_SEEN      16
extern void sub_00080BD0_gen(void);
OVERRIDE(00080BD0)
{
    static struct { uint32_t obj, f308, f2f8, f2dc, f2e0; } seen[TALKPT_SEEN];
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t self = g_ecx;
    sub_00080BD0_gen();
    if (evt_on()) jsrf_evt_char(self);
    if (ev_log_on() && xbox_guest_span(self, CHR_POSITION + 3 * sizeof(float))) {
        uint32_t f308 = *(const uint32_t *)(m + self + CHR_TALK_ASKED);
        uint32_t f2f8 = *(const uint32_t *)(m + self + CHR_TALK_POINT);
        uint32_t f2dc = *(const uint32_t *)(m + self + CHR_TALK_2DC);
        uint32_t f2e0 = *(const uint32_t *)(m + self + CHR_TALK_2E0);
        const float *pos = (const float *)(m + self + CHR_POSITION);
        int i, slot = -1;
        for (i = 0; i < TALKPT_SEEN; i++) {
            if (seen[i].obj == self) { slot = i; break; }
            if (!seen[i].obj) { seen[i].obj = self; seen[i].f308 = ~f308; slot = i; break; }
        }
        if (slot >= 0 && (seen[slot].f308 != f308 || seen[slot].f2f8 != f2f8
                          || seen[slot].f2dc != f2dc || seen[slot].f2e0 != f2e0)) {
            recomp_log(RL_INFO, TALKPT, " t=%.2f flip %u char %08X at (%.1f %.1f %.1f): +308=%08X +2F8=%08X +2DC=%08X +2E0=%08X\n",
                    jsrf_now(), nv2a_gl_flips(), self, pos[0], pos[1], pos[2], f308, f2f8, f2dc, f2e0);
            seen[slot].f308 = f308; seen[slot].f2f8 = f2f8;
            seen[slot].f2dc = f2dc; seen[slot].f2e0 = f2e0;
        }
    }
}


/* ---- who opens a talk ------------------------------------------------------
 * sub_0006D9A0 constructs the talk display (class 0x1CC5D0; args: owner,
 * 0x1DDE, 0x10, talk id, camera shot, scene position, ...). sub_00052780 is
 * the stage script's talk op, which also moves the player to the scene. */
extern void sub_0006D9A0_gen(void);
OVERRIDE(0006D9A0)
{
    if (ev_log_on()) {
        recomp_log(RL_INFO, TALKOPEN, " t=%.2f flip %u display %08X from %08X args %08X %08X %08X talk=%d shot=%d %08X %08X\n",
                jsrf_now(), nv2a_gl_flips(), g_ecx, GARG(0), GARG(1), GARG(2), GARG(3),
                (int32_t)GARG(4), (int32_t)GARG(5), GARG(6), GARG(7));
    }
    sub_0006D9A0_gen();
}
extern void sub_00052780_gen(void);
OVERRIDE(00052780)
{
    if (ev_log_on()) {
        recomp_log(RL_INFO, TALKOP, " t=%.2f flip %u script talk op, this=%08X from %08X\n",
                jsrf_now(), nv2a_gl_flips(), g_ecx, GARG(0));
    }
    sub_00052780_gen();
}


/* ---- the stage's blocking-entry list ------------------------------------------
 * sub_00057DE0 (thiscall, the event object) scans header+0x18C (count at
 * +0x190, 0x54-byte entries): the first entry whose flag conditions hold and
 * whose op is 0xE2..0xF9 is returned and becomes a mode (0xE7 = open a talk).
 * Only op 0xF6 also asks the player (message 0x1AF). JSRF_TALK_LOG=1 dumps
 * the list and the trigger list (header+0x17C / +0x180) once, and logs every
 * entry this returns. Where it returns none, a rival's preview may end
 * here at a second press of A, with Skip cutscenes on (preview_skip,
 * below). */
static void jsrf_dump_entries(const char *what, uint32_t ents, uint32_t n)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t i;
    recomp_log(RL_INFO, LIST, " %s: %u entries at %08X\n", what, n, ents);
    for (i = 0; i < n && i < LIST_DUMP_MOST && xbox_guest_span(ents, (i + 1) * TRIGGER_SIZE); i++) {
        const uint32_t *e = (const uint32_t *)(m + ents + i * TRIGGER_SIZE);
        char line[768]; int len;
        len = snprintf(line, sizeof line, "[" RL_TAG_LIST "]   %s #%-3u op 0x%02X args %08X %08X %08X %08X %08X %08X",
                       what, i, e[4], e[5], e[6], e[7], e[8], e[9], e[10]);
        trigger_flags_text(line, len, (int)sizeof line, e);
        recomp_log_text(RL_INFO, LIST, "%s\n", line);
    }
}
extern void sub_00057DE0_gen(void);
OVERRIDE(00057DE0)
{
    static uint32_t dumped;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t self = g_ecx, hdr = 0;
    int on = ev_log_on() && xbox_guest_span(self, FLOW_SCRIPT_END);
    if (on) {
        hdr = *(const uint32_t *)(m + self + FLOW_SCRIPT);
        if (xbox_guest_span(hdr, MS_BLOCKING_COUNT + 4u) && hdr != dumped) {
            dumped = hdr;
            jsrf_dump_entries("blocking", *(const uint32_t *)(m + hdr + MS_BLOCKING), *(const uint32_t *)(m + hdr + MS_BLOCKING_COUNT));
            jsrf_dump_entries("trigger", *(const uint32_t *)(m + hdr + MS_TRIGGERS), *(const uint32_t *)(m + hdr + MS_TRIGGER_COUNT));
        }
    }
    sub_00057DE0_gen();
    preview_skip(self);
    if (on && (int32_t)g_eax >= 0) {
        uint32_t ents = *(const uint32_t *)(m + hdr + MS_BLOCKING);
        uint32_t cur = *(const uint32_t *)(m + self + FLOW_BLOCKING_AT);
        recomp_log(RL_INFO, BLOCK, " t=%.2f flip %u returned op 0x%02X, entry #%d\n",
                jsrf_now(), nv2a_gl_flips(), g_eax,
                (cur >= ents && ents) ? (int)((cur - ents) / TRIGGER_SIZE) : -1);
    }
}


/* ---- the zone test ----------------------------------------------------------
 * sub_0004A6F0(point, zone) -> 1 if the point is on the inner side of all six
 * planes of the zone (6 plane points at zone+0x00, 6 normals at zone+0x48):
 * dot(plane_point - point, normal) must not be below 0 (a NaN counts as
 * inside, on the console too). The event-scene registry uses it to decide
 * that a character has walked into a talk zone. JSRF_TALK_LOG=1 logs the
 * first 24 "inside" answers and a few "outside" ones, with the numbers. */
#define ZONE_SIZE        0x90u
#define ZONE_FROM        0x0006C6E0u  /* the event-scene registry's update, whose calls are logged, */
#define ZONE_FROM_END    0x0006C840u  /*   to its end; */
#define ZONE_2_AT_1      0x0006C769u  /*   its two calls that test a registration's second zone */
#define ZONE_2_AT_2      0x0006C7E2u
#define ZONE_LOG_AFTER   60.0         /* seconds, as the title's own checks would use up the lines */
#define ZONE_SAID_INSIDE 24
#define ZONE_SAID_OUTSIDE 12
#define REGISTRY_FIRST   0x004u       /* the event-scene registry: -> its first registration */
#define REG_TYPE         0x008u       /* a registration: its type, */
#define REG_SHOT         0x00Cu       /*   camera shot, */
#define REG_ZONE         0x050u       /*   zone, */
#define REG_ZONE_2       0x0E0u       /*   second zone, */
#define REG_ID           0x178u       /*   id, */
#define REG_SCENE        0x17Cu       /*   scene (the log's task), */
#define REG_IN           0x180u       /*   the probe inside its zone, its index + 1, */
#define REG_PARAM        0x184u
#define REG_NEXT         0x18Cu       /*   -> the next */
#define REG_SIZE         0x190u
#define PROBE_INDEX      0x00Cu       /* a probe: its index, */
#define PROBE_UNKNOWN    0x024u       /*   and four words from here whose meaning isn't known */
#define INZONE_SAID_FALSE 4
#define INZONE_REGS_MOST 16
extern void sub_0004A6F0_gen(void);
OVERRIDE(0004A6F0)
{
    static unsigned n_in, n_out;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t pt = GARG(1), zone = GARG(2), from = GARG(0);
    sub_0004A6F0_gen();
    /* Only the event-scene registry's calls (sub_0006C6E0), and only once the
     * stage is running: the title's own zone checks would use up the budget. */
    if (ev_log_on() && from >= ZONE_FROM && from < ZONE_FROM_END && jsrf_now() > ZONE_LOG_AFTER
        && xbox_guest_span(pt, 3 * sizeof(float)) && xbox_guest_span(zone, ZONE_SIZE)
        && ((g_eax && n_in < ZONE_SAID_INSIDE) || (!g_eax && n_out < ZONE_SAID_OUTSIDE))) {
        const float *p = (const float *)(m + pt), *z = (const float *)(m + zone);
        char line[640]; int len = 0, i;
        if (g_eax) n_in++; else n_out++;
        len += snprintf(line + len, sizeof line - len,
                        "[" RL_TAG_ZONE "] t=%.2f %s from %08X point %08X (%.1f %.1f %.1f) zone %08X dots",
                        jsrf_now(), g_eax ? "INSIDE" : "outside", from, pt, p[0], p[1], p[2], zone);
        for (i = 0; i < ZONE_PLANES; i++) {
            const float *q = z + 3 * i, *nv = z + ZONE_NORMALS / 4 + 3 * i;
            float d = (q[0] - p[0]) * nv[0] + (q[1] - p[1]) * nv[1] + (q[2] - p[2]) * nv[2];
            len += snprintf(line + len, sizeof line - len, " %.1f", d);
        }
        len += snprintf(line + len, sizeof line - len, "  p0 (%.1f %.1f %.1f) n0 (%.2f %.2f %.2f)",
                        z[0], z[1], z[2], z[ZONE_NORMALS / 4], z[ZONE_NORMALS / 4 + 1], z[ZONE_NORMALS / 4 + 2]);
        {   /* which registration, which probe */
            uint32_t reg = (from == ZONE_2_AT_1 || from == ZONE_2_AT_2) ? zone - REG_ZONE_2 : zone - REG_ZONE;
            const uint32_t *r = (const uint32_t *)(m + reg);
            const uint32_t *pr = (const uint32_t *)(m + pt);
            len += snprintf(line + len, sizeof line - len,
                            "  reg %08X id=%u task=%u param=%u type=%u shot=%d | probe idx=%d +24=%u +28=%u +2C=%u +30=%u",
                            reg, r[REG_ID / 4], r[REG_SCENE / 4], r[REG_PARAM / 4], r[REG_TYPE / 4], (int32_t)r[REG_SHOT / 4],
                            (int32_t)pr[PROBE_INDEX / 4], pr[PROBE_UNKNOWN / 4], pr[PROBE_UNKNOWN / 4 + 1],
                            pr[PROBE_UNKNOWN / 4 + 2], pr[PROBE_UNKNOWN / 4 + 3]);
        }
        recomp_log_text(RL_INFO, ZONE, "%s\n", line);
    }
}


/* ---- "has character <a> walked into the zone of scene <b>?" --------------------
 * sub_0006C680(a, b), thiscall on the event-scene registry (0x20C750): true
 * if a registration with +0x17C == b has +0x180 == a + 1 (the registry's
 * per-frame update, sub_0006C6E0, sets +0x180 to the index + 1 of a probe it
 * finds inside the scene's zone). Trigger op 0x04 uses it: Gum's lesson
 * waits on (0, 1) -- the player inside scene 1's zone. JSRF_TALK_LOG=1 logs
 * every true answer and the first false ones, with every registration. */
extern void sub_0006C680_gen(void);
OVERRIDE(0006C680)
{
    static unsigned n_false;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t self = g_ecx, a = GARG(1), b = GARG(2), from = GARG(0);
    sub_0006C680_gen();
    if (ev_log_on() && xbox_guest_span(self, REGISTRY_FIRST + 4u) && (g_eax || n_false < INZONE_SAID_FALSE)) {
        uint32_t reg = *(const uint32_t *)(m + self + REGISTRY_FIRST);
        int k = 0;
        if (!g_eax) n_false++;
        recomp_log(RL_INFO, INZONE, " t=%.2f flip %u (%u, %u) -> %u from %08X; regs:", jsrf_now(),
                nv2a_gl_flips(), a, b, g_eax, from);
        while (xbox_guest_span(reg, REG_SIZE) && k++ < INZONE_REGS_MOST) {
            const uint32_t *r = (const uint32_t *)(m + reg);
            recomp_log_more(" [%08X id=%u task=%u in=%u]", reg, r[REG_ID / 4], r[REG_SCENE / 4], r[REG_IN / 4]);
            reg = r[REG_NEXT / 4];
        }
        recomp_log_more("\n");
    }
}


