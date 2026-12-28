/* Run with: python tests/xbe_check/run.py
 *
 * port/xbe_check.c on made-up headers: each build's section table, as its
 * disc has it, with nothing of the game's own. The tables are written out
 * here again, so a slip in xbe_check.c's shows. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "xbe_check.h"

#define HEAD     4096u
#define BASE     0x00010000u
#define SECTIONS 11u
#define TABLE    0x400u
#define CERT     0x200u
#define US_TITLE  0x5345000Au
#define PAL_TITLE 0x49470018u

static const uint32_t k_us[SECTIONS][4] = {      /* address, size, place in the file, size there */
    { 0x011000, 0x17BB30, 0x001000, 0x17BB30 }, { 0x18CB40, 0x0117F8, 0x17D000, 0x00E6B0 },
    { 0x19E340, 0x01C55C, 0x18C000, 0x01C32C }, { 0x1BA8A0, 0x001210, 0x1A9000, 0x001210 },
    { 0x1BBAC0, 0x000CFC, 0x1AB000, 0x000CFC }, { 0x1BC7C0, 0x007798, 0x1AC000, 0x007798 },
    { 0x1C3F60, 0x027800, 0x1B4000, 0x0277F0 }, { 0x1EB760, 0x092914, 0x1DC000, 0x044574 },
    { 0x27E080, 0x006D98, 0x221000, 0x006D84 }, { 0x284E20, 0x002800, 0x228000, 0x002800 },
    { 0x287620, 0x001000, 0x22B000, 0x001000 },
};
static const uint32_t k_pal[SECTIONS][4] = {
    { 0x011000, 0x17C600, 0x001000, 0x17C600 }, { 0x18D600, 0x0117F8, 0x17E000, 0x00E6B0 },
    { 0x19EE00, 0x01C55C, 0x18D000, 0x01C32C }, { 0x1BB360, 0x001210, 0x1AA000, 0x001210 },
    { 0x1BC580, 0x000CFC, 0x1AC000, 0x000CFC }, { 0x1BD280, 0x007798, 0x1AD000, 0x007798 },
    { 0x1C4A20, 0x02C9E0, 0x1B5000, 0x02C9D0 }, { 0x1F1400, 0x093534, 0x1E2000, 0x045174 },
    { 0x284940, 0x006D98, 0x228000, 0x006D84 }, { 0x28B6E0, 0x002800, 0x22F000, 0x002800 },
    { 0x28DEE0, 0x001000, 0x232000, 0x001000 },
};

static int failed;
#define CHECK(x) do { if (!(x)) { printf("test_main.c:%d: %s\n", __LINE__, #x); failed++; } } while (0)

static unsigned char x[HEAD];
static char why[1024];

static void put(size_t at, uint32_t v)
{
    x[at] = (unsigned char)v; x[at + 1] = (unsigned char)(v >> 8);
    x[at + 2] = (unsigned char)(v >> 16); x[at + 3] = (unsigned char)(v >> 24);
}

static void make(const uint32_t t[SECTIONS][4], uint32_t title, uint32_t region)
{
    static const char name[] = "Jet Set Radio Future";
    size_t i, k;
    memset(x, 0, sizeof x);
    memcpy(x, "XBEH", 4);
    put(0x104, BASE); put(0x114, 0x3C5F7276u); put(0x118, BASE + CERT);
    put(0x11C, SECTIONS); put(0x120, BASE + TABLE);
    put(CERT + 0x08, title); put(CERT + 0xA0, region); put(CERT + 0xAC, 1);
    for (i = 0; name[i]; i++) x[CERT + 0x0C + 2 * i] = (unsigned char)name[i];
    for (i = 0; i < SECTIONS; i++)
        for (k = 0; k < 4; k++) put(TABLE + i * 56 + 4 + 4 * k, t[i][k]);
}

static int check(size_t n) { return jsrf_xbe_check(x, n, why, sizeof why); }

/* What this program is built as makes of a supported build's files. */
static void takes(int build)
{
    CHECK(jsrf_xbe_build(x, HEAD) == build);
#ifdef JSRF_ENGINE_BUILD
    if (build != JSRF_ENGINE_BUILD) {
        CHECK(check(HEAD) == JSRF_XBE_REBUILD);
        CHECK(strstr(why, "Build the engine again") != NULL);
        CHECK(strstr(why, jsrf_xbe_build_name(build)) != NULL);
        CHECK(strstr(jsrf_xbe_detail(), jsrf_xbe_build_name(JSRF_ENGINE_BUILD)) != NULL);
        return;
    }
#endif
    CHECK(check(HEAD) == JSRF_XBE_OK);
    CHECK(!why[0]);
}

static void refused(size_t n, const char *says)
{
    CHECK(jsrf_xbe_build(x, n) == JSRF_BUILD_NONE);
    CHECK(check(n) == JSRF_XBE_OTHER);
    if (!strstr(why, says)) { printf("not \"%s\" in: %s\n", says, why); failed++; }
}

int main(void)
{
    make(k_us, US_TITLE, 1);
    takes(JSRF_BUILD_US);
    put(CERT + 0xA0, 7);                        /* a region patch */
    takes(JSRF_BUILD_US);
    make(k_pal, PAL_TITLE, 4);
    takes(JSRF_BUILD_PAL);
    put(CERT + 0x08, US_TITLE); put(CERT + 0xA0, 7);   /* a translation that changed both */
    takes(JSRF_BUILD_PAL);

    make(k_pal, PAL_TITLE, 4);
    put(TABLE + 6 * 56 + 4, 0x1C4A40);          /* a section moved */
    refused(HEAD, "European (PAL) build");
    CHECK(strstr(jsrf_xbe_detail(), "IG-024") != NULL);
    make(k_us, US_TITLE, 1);
    put(TABLE + 6 * 56 + 4, 0x1C3F80);
    refused(HEAD, "North America");
    CHECK(strstr(jsrf_xbe_detail(), "its section 7 at 0x001C3F80") != NULL);
    make(k_us, US_TITLE, 2);
    put(0x11C, SECTIONS + 1);                   /* one more */
    refused(HEAD, "Japanese-region");
    make(k_us, US_TITLE, 1);
    put(0x104, BASE - 0x100); put(0x118, BASE - 0x100 + CERT);   /* another base */
    refused(HEAD, "North America");
    make(k_us, US_TITLE, 1);
    refused(TABLE + 3 * 56, "North America");   /* the table past the end */
    CHECK(strstr(jsrf_xbe_detail(), "does not fit") != NULL);
    make(k_pal, 0x4D530004u, 7);
    put(TABLE + 4, 0x12000);
    x[CERT + 0x0C] = 'H'; x[CERT + 0x0E] = 0;
    refused(HEAD, "another game's files");
    make(k_us, US_TITLE, 1);
    refused(0x100, "not an Xbox program");
    memcpy(x, "MZ\x90", 4);
    refused(HEAD, "not an Xbox program");

    CHECK(!strcmp(jsrf_xbe_build_key(JSRF_BUILD_US), "us"));
    CHECK(!strcmp(jsrf_xbe_build_key(JSRF_BUILD_PAL), "pal"));
    CHECK(!strcmp(jsrf_xbe_build_key(JSRF_BUILD_NONE), ""));
    return failed != 0;
}
