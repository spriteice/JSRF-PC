#ifndef NV2A_PROGRAM_H
#define NV2A_PROGRAM_H

#include <stdint.h>
#include "nv2a_psh_consts.h"
#include "nv2a_vsh.h"

/*
 * Room for a level's shaders, and a lookup that does not walk the table.
 *
 * 128 slots was a menu's worth. This title's title-screen level alone uses
 * many hundreds of distinct (vertex program, combiner) pairs, so the table was
 * full within seconds and every miss evicted a slot chosen by hash -- often
 * one needed again a few draws later. The result is a backend that compiles
 * GLSL forever: a sampling profile taken in the level found 962 of 4,478
 * samples inside the driver's shader compiler, in the middle of the frame.
 *
 * With room for the level the compiles happen once. The lookup is open
 * addressing from the hash rather than a scan of every slot, because a scan of
 * 2048 entries per draw would cost more than the thrashing did.
 */
#define PROG_CACHE 2048
struct Nv2aProgSlot {
    uint32_t hash;      /* vertex program and combiner state together */
    int      used;
    uint32_t last_draw; /* for eviction, if a title ever does fill this */
    uint32_t prog;      /* the device's program; it knows where each uniform is */
    uint16_t inputs;
    uint8_t  tex_made;  /* bit n: the draw works oTn out, not the mesh's own (3D upscaling) */
    uint8_t  uses_a0;   /* indexes the constant file through the address register */
    uint8_t  a0_input;  /* the v register the index comes from, 0xFF if unknown */
    uint32_t csync;     /* constants stamped before this it already has; 0 none */
    char    *dis;       /* disassembly, kept only when a dump is armed */
};

/* Last state actually pushed to GL.
 *
 * A title issues thousands of small batches a frame and changes almost
 * nothing between them, so the honest cost of a draw here is not the
 * triangles, it is the hundred redundant GL calls around them: sixteen
 * attribute pointers, three kilobytes of constants and half a dozen state
 * toggles, per draw, all identical to the last one. Remembering what was set
 * turns that into a handful of calls. */
struct Nv2aLastSet {
    int      prog_slot;
    uint32_t tex0;
    int      tex_enable;
    float    tex_sx, tex_sy;
    int      alpha_func;
    float    alpha_ref;
    float    vp_scale[4], vp_off[4];
    float    wide_shift;
    float    wide_across;
    float    wide_off;
    float    hud_size[3];
    uint32_t fbo_w, fbo_h;      /* the surface size vpSurface and vpRect hold */
    uint32_t psh_c[NV2A_PSH_NCONSTS];   /* the combiner constants, as words */
    int      psh_ok;                    /* ... and whether the program has them */
};

/*
 * When each constant last changed, by a clock that ticks once per upload
 * that follows a change (see the upload in do_draw). A program is sent the
 * constants stamped at or after the tick it was last brought up to date at,
 * rather than all 192 whenever any one changed or the program did: this
 * title sends its matrices around nearly every draw and switches programs
 * twenty times a frame, and re-sending the whole file each time was three
 * hundred 3 KB uploads a frame -- most of it values the program already had.
 */
struct Nv2aConstStamps {
    uint32_t stamp[NV2A_VSH_NUM_CONSTS];
    uint32_t clock;    /* the stamp a change gets now */
    uint32_t last;         /* the newest stamp given out */
};

const struct Nv2aConstStamps *program_const_stamps(void);
void program_const_changed(uint32_t i);
void program_consts_sent(int slot);

#define SC_LAYOUT 2

int nv2a_gl_uses(int slot, int id);
int gl_z01(void);
uint32_t psh_hash(void);
void psh_consts_send(int slot);
int sc_state_emit(uint32_t kind, const unsigned char *st, uint32_t len, char *v, char *f);
int program_for_current(void);

struct Nv2aProgSlot *program_slots(void);
struct Nv2aLastSet *program_last(void);
uint32_t program_dead_count(unsigned stage, unsigned reason);

#endif /* NV2A_PROGRAM_H */
