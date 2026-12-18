/* The game's push animation fires a positional one-shot. sub_001192E0
 * selects from the bank's copies, falling back to copy zero if all are
 * busy. sub_001191D0 explicitly stops that buffer before replaying it.
 * Even perfect APU timing can therefore cut off a different skater.
 *
 * Optionally use the game's own duplicate-buffer path for this event.
 * Leave culling, volume, playback, the public handle and all persistent
 * loops to the game. The group owns the copies and releases them with
 * the bank. Never cache a guest object across calls. */
#include "overrides.h"
#include "apu/apu.h"
#include <string.h>

extern void sub_000A2200_gen(void);
extern void sub_001191D0_gen(void);
extern void sub_001189D0_gen(void);
extern void sub_00168670(void);  /* engine: get buffer status */
extern void sub_001695A0(void);  /* group: register one buffer */
extern void sub_00168610(void);  /* engine: set buffer parameters */

enum {
    ENGINE_PTR = 0x002589F4, ENGINE_CLASS = 0x001E3A70, GROUP_CLASS = 0x001E3B00,
    GROUP_BEGIN = 0x20, GROUP_END = 0x24,
    BANK_COUNT = 0x3F18, BANK_TABLE = 0x3F1C,
    SAMPLES = 4, COPIES = 8, BANK_FLAGS = 12, ONESHOTS = 0x1C, CONFIG = 0x38,
    CONFIG_SIZE = 20, FLAGS = 4, NEAR_DIST = 12, FAR_DIST = 16,
    STATUS_RET = 0x00119299, REGISTER_RET = 0x00169E2E, CONFIG_RET = 0x00119184,
    PUSH_COPIES = 4
};

static RECOMP_TLS uint32_t push_position;
typedef struct { uint32_t bank, sound, offset; } Placement;
static RECOMP_TLS Placement placement;

static uint32_t word(uint32_t base, uint32_t offset)
{
    uint32_t value;
    if (!xbox_guest_span_in(xbox_guest_ram(), base, (uint64_t)offset + 4)) return 0;
    memcpy(&value, (uint8_t *)g_xbox_mem_offset + base + offset, sizeof value);
    return value;
}

static uint32_t status(uint32_t engine, uint32_t bank, uint32_t id, uint32_t *bits)
{
    GuestStack stack = guest_scratch(4);
    uint32_t args[] = { engine, bank, id, g_esp };
    GARG(0) = 0;
    uint32_t result = guest_call_cdecl(sub_00168670, STATUS_RET, 4, args);
    *bits = GARG(0);
    guest_stack_restore(stack);
    return result;
}

/* Match the shared sample descriptor in sub_00118D70's copy loop.
 * Both source and destination are one-based within the same group. */
static int duplicate_buffer(uint32_t group, uint32_t source, uint32_t id)
{
    uint32_t desc[0x38 / 4] = { 0x38, 0x18007, 0x40110, 0, id, source };
    desc[0x30 / 4] = 1;  /* one-shot */
    GuestStack stack = guest_scratch(sizeof desc);
    uint32_t args[] = { group, g_esp };
    memcpy(&GARG(0), desc, sizeof desc);
    uint32_t result = guest_call_cdecl(sub_001695A0, REGISTER_RET, 2, args);
    guest_stack_restore(stack);
    return (int32_t)result >= 0;
}

/* The bank loader sets the two distances separately after registration.
 * Set them on reuse too so a failed setup can be retried safely. */
static int distances(uint32_t engine, uint32_t bank, uint32_t id, uint32_t config)
{
    uint32_t settings[0x48 / 4] = { 0x48, 0x300 };
    uint32_t spatial[0x4C / 4] = { 0x4C };
    spatial[0x34 / 4] = word(config, NEAR_DIST);
    spatial[0x38 / 4] = word(config, FAR_DIST);
    GuestStack stack = guest_scratch(sizeof settings + sizeof spatial);
    uint32_t args[] = { engine, bank, id, g_esp };
    settings[0x44 / 4] = g_esp + sizeof settings;
    memcpy(&GARG(0), settings, sizeof settings);
    memcpy(&GARG(0x48 / 4), spatial, sizeof spatial);
    uint32_t result = guest_call_cdecl(sub_00168610, CONFIG_RET, 4, args);
    guest_stack_restore(stack);
    return (int32_t)result >= 0;
}

static uint32_t choose_copy(uint32_t engine, uint32_t bank, uint32_t sound,
                            uint32_t count, uint32_t config)
{
    uint32_t begin = word(engine, GROUP_BEGIN), end = word(engine, GROUP_END);
    if (begin >= end || bank >= (end - begin) / 4) return 0;
    uint32_t group = word(begin, bank * 4);
    if (word(group, 0) != GROUP_CLASS) return 0;

    for (uint32_t copy = 1; copy < PUSH_COPIES; ++copy) {
        uint32_t bits, id = sound + 1 + copy * count;
        uint32_t result = status(engine, bank, id, &bits);
        if (result == 0x800710D8u) {  /* group lookup found no such slot */
            if (!duplicate_buffer(group, sound + 1, id)) return 0;
        } else if ((int32_t)result < 0) {
            return 0;
        } else if (bits & 0x80000001u) {
            continue;
        }
        return distances(engine, bank, id, config) ? copy : 0;
    }
    return 0;
}

static Placement push_buffer(uint32_t manager, uint32_t index, uint32_t bank, uint32_t sound)
{
    Placement selected = { bank, sound, 0 };
    if (bank >= 100 || index >= word(manager, BANK_COUNT) ||
        index > (UINT32_MAX - BANK_TABLE) / 4) return selected;
    uint32_t entry = word(manager, BANK_TABLE + index * 4);
    uint32_t count = word(entry, SAMPLES);
    if (word(entry, 0) != bank || word(entry, COPIES) != 1 ||
        sound >= count || count > UINT16_MAX / PUSH_COPIES ||
        (word(entry, BANK_FLAGS) & 1) || !word(word(entry, ONESHOTS), sound * 4))
        return selected;
    uint32_t configs = word(entry, CONFIG);
    if (!xbox_guest_span(configs, count * CONFIG_SIZE)) return selected;
    uint32_t config = configs + sound * CONFIG_SIZE;
    if (word(config, FLAGS) & 0x10000) return selected;

    uint32_t engine = word(ENGINE_PTR, 0), bits;
    if (word(engine, 0) != ENGINE_CLASS) return selected;
    uint32_t result = status(engine, bank, sound + 1, &bits);
    int enabled = sw_given(SW_JSRF_SKATE_OVERLAP);
    uint32_t copy = 0;
    if (enabled && (int32_t)result >= 0 && (bits & 0x80000001u))
        copy = choose_copy(engine, bank, sound, count, config);
    if (sw_given(SW_RECOMP_APU_STATS))
        recomp_log(RL_INFO, VOICE, " push req=%u where=%08X bank=%u sound=%u status=%08X hr=%08X overlap=%d copy=%u\n",
                   mcpx_apu_current_request(), push_position, bank, sound, bits, result, enabled, copy);
    selected.offset = copy * count;
    if (copy) GARG(3) = copy;
    return selected;
}

OVERRIDE(000A2200)
{
    uint32_t saved = push_position;
    push_position = 0;
    if ((sw_given(SW_JSRF_SKATE_OVERLAP) || sw_given(SW_RECOMP_APU_STATS)) &&
        xbox_guest_span(g_ecx, CHR_POSITION + 12))
        push_position = g_ecx + CHR_POSITION;
    sub_000A2200_gen();
    push_position = saved;
}

OVERRIDE(001191D0)
{
    Placement saved = placement;
    placement.offset = 0;
    if (push_position && GARG(4) == push_position && GARG(3) == 0)
        placement = push_buffer(g_ecx, GARG(5), GARG(1), GARG(2));
    sub_001191D0_gen();
    placement = saved;
}

/* The game's positioning helper resolves the public handle back to
 * copy zero. Redirect only its final buffer call, after distance checks. */
OVERRIDE(001189D0)
{
    if (placement.offset && GARG(1) == placement.bank && GARG(2) == placement.sound)
        GARG(2) += placement.offset;
    sub_001189D0_gen();
}
