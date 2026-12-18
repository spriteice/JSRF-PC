/* Synthetic frames for the actual overrides. Expected byte counts come
 * from the calling conventions, independently of override_table.h. */
#include <string.h>
#include "overrides.h"
#include "pad.h"
#include "prompt_buttons.h"
#include "input_prompts.h"
#include "random_graffiti.h"

#define CHECK(expr) do { if (!(expr)) { \
    fprintf(stderr, "override_returns:%d: %s\n", __LINE__, #expr); exit(1); \
} } while (0)

#define ENTRY   0x80000u
#define SPOT    0x20000u
#define MESH    0x30000u
#define TEX     0x40000u
#define DRAW_RA 0x0003FB82u
static _Alignas(uint32_t) uint8_t guest[0x400000];
struct KeysCamera s_keys_cam[4];

void sub_001C3E14(void);
void sub_00042EE0(void);
void sub_0017CAB0(void);

static unsigned xpp_result, filtered;
void sub_001C3E14_gen(void)
{
    CHECK(GARG(1) == 0x11000 && GARG(2) == 0x11200);
    guest[0x11200] = 77;
    g_eax = xpp_result;
    g_esp += 12;
}
uint32_t pad_after_state(uint32_t port, uint8_t *state)
{
    CHECK(state == guest + 0x11200 && *state == 77 && port == 3);
    ++filtered;
    return 15;
}
static void pad_call(unsigned result)
{
    uint32_t node = 0x12000;
    xpp_result = result;
    filtered = 0;
    g_esp = ENTRY;
    GARG(0) = 0x12345;
    GARG(1) = 0x11000;
    GARG(2) = 0x11200;
    GARG(3) = 42;
    MEM32(0x11000) = 0x11102; /* second packed XID record */
    memcpy(guest + 0x11102, &node, 4);
    MEM32(0x12014) = 3;
    sub_001C3E14();
    CHECK(g_eax == (result ? result : 15) && filtered == !result);
    CHECK(g_esp == ENTRY + 12 && GARG(0) == 42);
}

/* The generated draw returns once per invocation. Intermediate passes
 * must get their own return address and leave no register changes behind. */
static unsigned passes, calls;
int random_graffiti_on(void) { return 1; }
double pad_now(void) { return 0; }
uint32_t adx_word(uint32_t va) { return MEM32(va); }

uint32_t random_graffiti_spot(RG_MEMORY mem, uint32_t spot, uint32_t id, uint32_t mesh,
                              uint32_t code, uint32_t number, uint32_t size, double t,
                              RANDOM_GRAFFITI_DRAW *draw)
{
    CHECK(mem.data == guest && spot == 0 && id == 9 && mesh == MESH);
    CHECK(code == 0 && number == 0 && size == RG_NO_KEY && t == 0);
    *draw = (RANDOM_GRAFFITI_DRAW){ .passes = passes, .parts = 1, .texture = { 10, 11 } };
    return passes;
}

void sub_00042EE0_gen(void)
{
    CHECK(g_esp == (calls + 1 < passes ? ENTRY - 4 : ENTRY));
    CHECK(GARG(0) == DRAW_RA && g_ecx == MESH && g_eax == 42);
    CHECK(MEM32(TEX + 4) == (passes ? 10 + calls : 9));
    g_eax = 100 + calls++;
    g_ecx = 0;
    g_esp += 4;
}

static void draw(unsigned count)
{
    passes = count;
    calls = 0;
    g_esp = ENTRY;
    GARG(0) = DRAW_RA;
    GARG(1) = 123;
    g_eax = 42;
    g_ecx = MESH;
    g_esi = SPOT;
    MEM32(SPOT + 0x90) = MESH;
    MEM32(MESH + 8) = TEX;
    MEM32(TEX) = 1;
    MEM32(TEX + 4) = 9;
    MEM32(MESH + RG_MESH_ROW) = 77;
    sub_00042EE0();
    CHECK(calls == (count ? count : 1));
    CHECK(g_esp == ENTRY + 4 && GARG(0) == 123);
    CHECK(g_eax == 99 + calls && g_ecx == 0);
    CHECK(MEM32(TEX + 4) == 9 && MEM32(MESH + RG_MESH_ROW) == 77);
}

/* A four-byte frame leaves esp numerically equal to the entry value. */
void sub_0017CAB0_gen(void)
{
    g_esp = g_esp - g_eax + 4;
    g_eax = 0;
}

static void probe(uint32_t frame)
{
    g_esp = ENTRY;
    g_eax = frame;
    sub_0017CAB0();
    CHECK(g_esp == ENTRY - frame + 4 && g_eax == 0);
}

/* A button's skipped node returns to the model walk, which then does
 * its own ret 8. Calling its generated draw would hit a failing stub. */
void sub_0005BE50(void);
uint32_t disp_models(void) { return 0x50000u; }
int input_prompts_art_now(void) { return PROMPT_ART_NINTENDO; }
void prompt_view(float *focal, float *tall, uint32_t view[4])
{
    *focal = *tall = 1;
    memset(view, 0, 4 * sizeof *view);
}

static int walked;
void sub_00047690_gen(void)
{
    CHECK(g_esp == ENTRY);
    g_esp -= 12;
    GARG(0) = 0x476B5;
    GARG(1) = g_ecx;
    GARG(2) = 0x60000;
    sub_0005BE50();
    CHECK(g_esp == ENTRY - 8 && GARG(0) == g_ecx && GARG(1) == 0x60000);
    g_esp += 8;
    walked++;
    g_esp += 12;
}

/* The HUD's font call delegates the original frame to the immediate draw. */
void sub_0003D5D0(void);
int widescreen_hud_text_now(void) { return 1; }
void sub_0003D610(void)
{
    CHECK(g_esp == ENTRY);
    g_eax = 71;
    g_esp += 4;
}

static void menu_returns(void)
{
    g_esp = ENTRY;
    g_ecx = MESH;
    MEM32(disp_models() + 4 * PROMPT_BUTTONS_A) = g_ecx;
    sub_00047690();
    CHECK(walked == 1 && g_esp == ENTRY + 12);

    g_esp = ENTRY;
    g_eax = 0;
    sub_0003D5D0();
    CHECK(g_eax == 71 && g_esp == ENTRY + 4);
}

/* The spin thread has no ret. The model and talk hooks remove five and
 * seven arguments respectively, plus the return address. */
static void return_sizes(void)
{
    g_esp = ENTRY;
    CHECK(override_return(ENTRY, OVERRIDE_BYTES(0013B180)) && g_esp == ENTRY);
    CHECK(override_return(ENTRY, OVERRIDE_BYTES(000C1340)) && g_esp == ENTRY + 24);
    /* Checking a frame the guest has already popped must leave it alone. */
    CHECK(override_return(ENTRY, OVERRIDE_BYTES(000C1340)) && g_esp == ENTRY + 24);
    g_esp = ENTRY;
    CHECK(override_return(ENTRY, OVERRIDE_BYTES(0006D9A0)) && g_esp == ENTRY + 32);
}

static void scratch_frames(void)
{
    g_esp = ENTRY;
    const GuestStack outer = guest_scratch(32);
    CHECK(g_esp == ENTRY - 32);
    const GuestStack inner = guest_scratch(16);
    CHECK(g_esp == ENTRY - 48);
    guest_stack_restore(inner);
    CHECK(g_esp == ENTRY - 32);
    guest_stack_restore(outer);
    CHECK(g_esp == ENTRY);

    /* The font measure already returned. Its aligned buffer must be
     * below the original frame, then restore the post-return position. */
    g_esp += 4;
    const GuestStack text = guest_text_scratch(ENTRY, 17);
    CHECK(g_esp == ENTRY - 48);
    guest_stack_restore(text);
    CHECK(g_esp == ENTRY + 4);
}

/* Two deliberately wrong generated returns in runtime.c. The wrapper
 * must report each site once and leave the evidence intact. */
void sub_001497DC(void);
void sub_0014A12E(void);
void sub_001497DC_gen(void) { g_esp += 4; }
void sub_0014A12E_gen(void) { g_esp += 24; }

static void mismatches(void)
{
    for (int i = 0; i < 2; i++) {
        g_esp = ENTRY;
        sub_001497DC();
        CHECK(g_esp == ENTRY + 4);
        g_esp = ENTRY;
        sub_0014A12E();
        CHECK(g_esp == ENTRY + 24);
    }
}

int main(int argc, char **argv)
{
    g_xbox_total_ram = sizeof guest;
    g_xbox_mem_offset = (ptrdiff_t)(uintptr_t)guest;
    if (argc == 2 && !strcmp(argv[1], "mismatch")) {
        mismatches();
        return 0;
    }
    return_sizes();
    scratch_frames();
    pad_call(0);
    pad_call(0x48F);
    draw(0);
    draw(1);
    draw(2);
    probe(0);
    probe(4);
    probe(0x1020);
    menu_returns();
    puts("override_returns: all cases pass");
    return 0;
}
