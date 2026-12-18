/* Exercise the real overrides against a small sound group. Model just
 * the guest calls they make, including the original stop-before-replay. */
#include "overrides.h"
#include <string.h>
uint32_t mcpx_apu_current_request(void) { return 42; }

void sub_000A2200(void);
void sub_001191D0(void);
void sub_001189D0(void);

enum {
    MANAGER = 0x10000, ENTRY = 0x20000, TYPES = 0x21000, CONFIGS = 0x22000,
    ENGINE = 0x23000, TABLE = 0x24000, TEST_GROUP = 0x25000, CHARACTER = 0x30000,
    STACK = 0x380000, BANK = 6, SAMPLE = 2, COUNT = 9, BASE = SAMPLE + 1,
    MAX_ID = COUNT * 4
};
static uint32_t ram[0x400000 / 4];
#define MEM(va) ram[(va) / 4]
#define CHECK(expr) do { if (!(expr)) { fprintf(stderr, "line %d: %s\n", __LINE__, #expr); exit(1); } } while (0)
static uint32_t present[MAX_ID + 1], busy[MAX_ID + 1], at[MAX_ID + 1];
static uint32_t chosen, checks, creates, stops, setups, fail_create, fail_setup, fail_status;

void sub_00168670(void)
{
    uint32_t id = GARG(3);
    CHECK(GARG(1) == ENGINE && GARG(2) == BANK && id <= MAX_ID);
    ++checks;
    MEM(GARG(4)) = busy[id];
    g_eax = fail_status ? 0x80004005u : present[id] ? 0 : 0x800710D8u;
    g_esp += 20;
}

void sub_001695A0(void)
{
    uint32_t d = GARG(2), id = MEM(d + 16);
    CHECK(GARG(1) == TEST_GROUP && id <= MAX_ID && !present[id]);
    CHECK(MEM(d) == 0x38 && MEM(d + 4) == 0x18007 && MEM(d + 8) == 0x40110);
    CHECK(MEM(d + 20) == BASE && MEM(d + 0x30) == 1);
    ++creates;
    if (!fail_create) present[id] = 1;
    g_eax = fail_create ? 0x8007000Eu : 0;
    g_esp += 12;
}

void sub_00168610(void)
{
    uint32_t id = GARG(3), settings = GARG(4), spatial = MEM(settings + 0x44);
    CHECK(GARG(1) == ENGINE && GARG(2) == BANK && id <= MAX_ID && present[id]);
    CHECK(MEM(settings) == 0x48 && MEM(settings + 4) == 0x300);
    CHECK(MEM(spatial) == 0x4C && MEM(spatial + 0x34) == 11 && MEM(spatial + 0x38) == 88);
    ++setups;
    g_eax = fail_setup ? 0x80004005u : 0;
    g_esp += 20;
}

void sub_001189D0_gen(void)
{
    uint32_t id = GARG(2) + 1;
    CHECK(GARG(1) == BANK && id <= MAX_ID && present[id]);
    at[id] = GARG(3);
    g_esp += 20;
}

void sub_001191D0_gen(void)
{
    chosen = GARG(2) + 1 + COUNT * GARG(3);
    CHECK(g_ecx == MANAGER && chosen <= MAX_ID && present[chosen]);
    uint32_t args[] = { BANK, SAMPLE, GARG(4), 0 };
    guest_call_cdecl(sub_001189D0, 0, 4, args);
    CHECK(at[chosen] == GARG(4));
    if (busy[chosen]) ++stops;
    busy[chosen] = 1;
    g_eax = BANK << 16 | SAMPLE;
    g_esp += 24;
}

static uint32_t play(uint32_t where)
{
    uint32_t args[] = { BANK, SAMPLE, 0, where, 0 };
    g_ecx = MANAGER;
    return guest_call_cdecl(sub_001191D0, 0, 5, args);
}

void sub_000A2200_gen(void)
{
    g_eax = play(g_ecx + CHR_POSITION);
    g_esp += 8;
}

static void push(uint32_t skater, uint32_t copy)
{
    g_ecx = CHARACTER + skater * 0x2000;
    g_esp = STACK;
    sub_000A2200();
    CHECK(g_esp == STACK + 8 && g_eax == (BANK << 16 | SAMPLE));
    CHECK(chosen == BASE + COUNT * copy);
}

int main(void)
{
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)ram;
    g_xbox_total_ram = sizeof ram;
    MEM(MANAGER + 0x3F18) = 1;
    MEM(MANAGER + 0x3F1C) = ENTRY;
    MEM(ENTRY) = BANK;
    MEM(ENTRY + 4) = COUNT;
    MEM(ENTRY + 8) = 1;
    MEM(ENTRY + 0x1C) = TYPES;
    MEM(TYPES + SAMPLE * 4) = 0xffff;
    MEM(ENTRY + 0x38) = CONFIGS;
    MEM(CONFIGS + SAMPLE * 20 + 12) = 11;
    MEM(CONFIGS + SAMPLE * 20 + 16) = 88;
    MEM(0x2589F4) = ENGINE;
    MEM(ENGINE) = 0x1E3A70;
    MEM(ENGINE + 0x20) = TABLE;
    MEM(ENGINE + 0x24) = TABLE + (BANK + 1) * 4;
    MEM(TABLE + BANK * 4) = TEST_GROUP;
    MEM(TEST_GROUP) = 0x1E3B00;
    present[BASE] = 1;

    push(0, 0);
    if (!sw_given(SW_JSRF_SKATE_OVERLAP)) {
        push(1, 0);
        CHECK(stops == 1 && !creates && !setups);
        CHECK(checks == (sw_given(SW_RECOMP_APU_STATS) ? 2u : 0u));
        return 0;
    }

    busy[BASE] = 0x80000000u;
    for (unsigned i = 1; i < 4; ++i) push(i, i);
    CHECK(creates == 3 && setups == 3 && !stops);
    for (unsigned i = 0; i < 4; ++i)
        CHECK(at[BASE + i * COUNT] == CHARACTER + i * 0x2000 + CHR_POSITION);
    push(4, 0);  /* group full */
    CHECK(stops == 1);
    busy[BASE + COUNT * 2] = 0;
    push(5, 2);
    CHECK(creates == 3 && stops == 1);

    uint32_t previous = checks;
    play(CHARACTER + 5 * 0x2000 + CHR_POSITION);  /* outside the animation */
    CHECK(chosen == BASE);
    MEM(TYPES + SAMPLE * 4) = 0;  /* loop */
    push(0, 0);
    MEM(TYPES + SAMPLE * 4) = 1;
    MEM(ENTRY + 8) = 2;  /* already has its own copies */
    push(0, 0);
    MEM(ENTRY + 8) = 1;
    MEM(ENTRY + 0x38) = 0xfffffff0u;
    push(0, 0);
    MEM(ENTRY + 0x38) = CONFIGS;
    CHECK(checks == previous);

    /* Fresh group at the same address. Failed status, registration or
     * distance setup leaves the original play path available. */
    memset(present, 0, sizeof present);
    memset(busy, 0, sizeof busy);
    present[BASE] = busy[BASE] = 1;
    fail_status = 1;
    push(0, 0);
    CHECK(creates == 3);
    fail_status = 0;
    fail_create = 1;
    push(0, 0);
    CHECK(creates == 4);
    fail_create = 0;
    fail_setup = 1;
    push(0, 0);
    CHECK(creates == 5);
    fail_setup = 0;
    push(0, 1);
    CHECK(creates == 5 && setups == 6);
    return 0;
}
