/*
 * JSRF-PC - is this the game the engine is made from?
 *
 * An engine runs one build of Jet Set Radio Future: the standalone US disc's
 * default.xbe, or the European (PAL) disc's. See xbe_check.c.
 */
#ifndef JSRF_XBE_CHECK_H
#define JSRF_XBE_CHECK_H

#include <stddef.h>

/* The builds of the game an engine can be made from. */
#define JSRF_BUILD_NONE     0
#define JSRF_BUILD_US       1   /* the standalone US disc's */
#define JSRF_BUILD_PAL      2   /* the European disc's, and its translations */

#define JSRF_XBE_OK         0   /* a supported build's program (or a patched copy of it): in the
                                 * engine, the one it was made from; elsewhere, any */
#define JSRF_XBE_MISSING    2   /* no default.xbe, or it cannot be read */
#define JSRF_XBE_OTHER      3   /* another program: another build of the game, or another game */
#define JSRF_XBE_NOT_IMAGE  4   /* a file that is not an Xbox disc image (jsrf_xbe_check_iso) */
#define JSRF_XBE_REBUILD    5   /* in the engine: another supported build's than its own */

/* Which build x is (n, as jsrf_xbe_check's): JSRF_BUILD_... */
int jsrf_xbe_build(const unsigned char *x, size_t n);

/* A build's short name ("us", "pal": JSRF_BUILD in port/CMakeLists.txt, and
 * tools/retarget's), and its name in a sentence, after "the". */
const char *jsrf_xbe_build_key(int build);
const char *jsrf_xbe_build_name(int build);

/* x, n: the start of default.xbe -- its header and section table, the first
 * 4 KB or the whole file. Returns one of the codes above; for anything but
 * JSRF_XBE_OK, why gets a sentence or two saying what the file is. */
int jsrf_xbe_check(const unsigned char *x, size_t n, char *why, size_t whyn);

/* The same for <game folder>/default.xbe, read from disk. */
int jsrf_xbe_check_folder(const char *game_dir, char *why, size_t whyn);

/* The same for a disc image, before unpacking it: whether it is an Xbox disc
 * image at all (or a zip, a compressed image...), then its default.xbe, read
 * from inside it (port/xiso.c). */
int jsrf_xbe_check_iso(const char *iso_path, char *why, size_t whyn);

/* After a JSRF_XBE_OTHER: how that file's section table differs from the
 * standalone US build's, for a log (the player's message leaves it out). */
const char *jsrf_xbe_detail(void);

/* What a player is told when the code is JSRF_XBE_OTHER, after "why". */
#define JSRF_XBE_OTHER_ADVICE \
    "JSRF-PC is translated from the game's program, address for address, and knows two of its " \
    "builds: the standalone US disc of Jet Set Radio Future (NTSC, 2002) and the European disc " \
    "(PAL, 2002), with its translations. The Japanese release and the Sega GT 2002 + JSRF combo " \
    "discs are built differently, and the game would crash a few seconds in. Use the files of a " \
    "standalone US disc or a European one."

/* The heading over any of these messages, in every app. */
#define JSRF_XBE_HEADING "These files won't work with JSRF-PC"

#endif
