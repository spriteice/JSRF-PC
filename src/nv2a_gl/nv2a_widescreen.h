#ifndef NV2A_WIDESCREEN_H
#define NV2A_WIDESCREEN_H

#include <stdint.h>

/* Widescreen: the window opens in its shape, and the frame's raster
 * follows it. */
int   nv2a_widescreen(void);
int   nv2a_wide_scene(void);
float nv2a_wide_aspect(void);
void  nv2a_set_widescreen(int on);
void  nv2a_set_wide_scene(int on);

int  nv2a_wide_shape(void);
void nv2a_set_wide_display(int w, int h);
void nv2a_set_wide_aspect(float a);
float nv2a_wide_squeeze(void);
void nv2a_set_wide_shape(int shape);
void wide_hud_frame_end(void);
void wide_fill_copies(int mode, uint32_t n, int indexed, int i32);
void wide_slab_right(int mode, uint32_t n, int indexed, int i32);
void wide_chain_anchor(void);

struct Nv2aWideFrame {
    int squeeze;   /* this draw's 2D squeeze, set in do_draw */
    float shift;   /* this draw's framed-3D or HUD move, title pixels, ditto */
    int hud;       /* the side its HUD piece moved it to, or none, ditto */
    float across;  /* how much wider a menu part drawn across comes out, less one, ditto */
    float off;     /* its x offset in NDC (wideOff): a chain stretched about its anchor, ditto */
    int whole;     /* whether its text runs the whole width, unclipped, ditto */
    int half;      /* the half of the screen a backdrop's copy is shown on, or none, ditto */
    int bar;       /* whether it is a bar that goes across (NV2A_WIDE_HUD_BARS), ditto */
    int slab;      /* whether it is a part's grid, drawn as a backdrop's two copies, ditto */
    int lines;     /* whether it is the pause map's yellow lines (nv2a_wide_lines), ditto */
    int map;       /* whether it is a menu's 3D map's (NV2A_WIDE_HUD_LINES), shown from NV2A_WIDE_LINES_TOP down, ditto */
    uint32_t slab_clip[4];  /* the right-hand copy's clip, raster pixels (wide_slab_right) */
    /* The HUD piece being drawn, from the game side's marks (nv2a_wide.h,
     * NV2A_WIDE_HUD_METHOD): its side, NV2A_WIDE_HUD_NONE between pieces, which
     * one, for the log, and its flags (NV2A_WIDE_HUD_OWN_VIEW,
     * NV2A_WIDE_HUD_ON_GRID, NV2A_WIDE_HUD_SIZED, NV2A_WIDE_HUD_LOW,
     * NV2A_WIDE_HUD_PLAIN). A sized
     * piece is sized only where its start mark found the viewport spanning the
     * frame (hud_whole, nv2a_wide_hud_whole_view): one player's HUD, not a
     * split screen's, whose pieces each sit in their player's view. */
    int hud_side;
    unsigned hud_piece;
    unsigned hud_flags;
    int hud_whole;
    /* This draw's size, from HUD scale (nv2a_hud_scale.h), set in do_draw: the
     * shader's hudSize, its size less one (0, as for every other draw, at the
     * game's own size), and the anchor it is sized about, in NDC. */
    float hud_size[3];
    /* Whether a plain menu has drawn in this frame so far, from the game side's
     * mark (NV2A_WIDE_HUD_FILL), and which, for the log: from the mark on, its
     * full-screen art is fitted into the 4:3 screen (do_draw), and at the flip
     * its sides are filled (nv2a_present). The flip ends it. The frame before was
     * filled (fill_last): the art is fitted from the frame's start, as
     * it may be drawn before the menu, by another object. A part moved to an
     * edge in the frame (moved: the HUD's, or a laid-out menu's) keeps
     * its sides from being filled, so the fill never paints over it. */
    int fill, fill_last, moved;
    unsigned fill_piece;
    /* A part over a filled frame's sides (NV2A_WIDE_HUD_OVER, the moving
     * rectangles) drawn in the frame so far: its sides were filled draw by draw
     * (nv2a_wide_fill_copy), and the flip leaves them as they are, rather than
     * copying columns over the part. */
    int over;
    /* The anchor of a chain of sliding parts over the sides (nv2a_wide.h,
     * NV2A_WIDE_HUD_ANCHOR): where its still carrier's origin landed, in NDC,
     * and whether one has since the frame's start. The flip ends it. */
    int anchor_ok;
    /* A strip of the filled frame's menu's art to hide at the top of the
     * picture (NV2A_WIDE_HUD_STRIP): how far into the 4:3 picture it runs, in
     * title pixels, plus one, or 0 for none. The flip ends it. */
    unsigned strip;
    /* This draw's copies on the sides (the side fill drawn draw by draw), set in
     * do_draw: whether it has them, and the clip it has of its own, x0, y0, x1,
     * y1 in raster pixels, the far edges exclusive, which they keep. */
    int copy;
    uint32_t copy_clip[4];
};

struct Nv2aWideFrame *nv2a_wide_frame(void);
int wide_display_height(void);
float wide_scale(void);

#endif /* NV2A_WIDESCREEN_H */
