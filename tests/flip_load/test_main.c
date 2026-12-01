/* JSRF's frames through the flip (nv2a_flip.c, as gl_method's FLIP_STALL
 * calls it): display buffers A and B, which it alternates, and an off-screen
 * surface in another format. Each frame binds the next display buffer and
 * flips, which shows the one copied into on the frame before, then copies the
 * off-screen frame into the bound buffer, clears the off-screen surface and,
 * unless it is loading, draws the scene. */
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "nv2a_flip.h"

/* The surfaces' cache, and what the flip reads of the registers. */
static struct Nv2aSurf nv2a_gl_surf[SURF_CACHE];
static struct { uint32_t color_offset, clip_w, clip_h, surf_format,
                draws, since_present, clear_color; } S;
static int shown, shown_slot, paced;

/* gl_method's FLIP_STALL: the frame shown (nv2a_present(1), which ends the
 * pass), or the flip held and paced (frame_pace). */
static void flip_stall(void)
{
    const struct Nv2aFlipRegs r = {
        .color_offset = S.color_offset, .clip_w = S.clip_w, .clip_h = S.clip_h,
        .surf_format = S.surf_format, .draws = S.draws,
        .since_present = S.since_present, .clear_color = S.clear_color };
    if (nv2a_flip(nv2a_gl_surf, &r)) {
        shown++;
        shown_slot = nv2a_flip_slot();
        S.since_present = 0;
    } else {
        paced++;
    }
}

enum { A, B, SCRATCH };
static const uint32_t display_fmt = 0x0007u, scratch_fmt = 0x0003u;
static int failed;

static void check(int ok, const char *what)
{
    if (!ok) { fprintf(stderr, "[FAIL] %s\n", what); failed = 1; }
}

static void draw(int slot)
{
    S.draws++;
    S.since_present++;
    nv2a_gl_surf[slot].last_draw = S.draws;
}

/* do_clear: a full-surface clear ends the pass, and when something was drawn
 * since the last one, captures the frame (nv2a_present(0)), which starts the
 * count of draws since a present again. */
static void clear_scratch(void)
{
    S.since_present = 0;
    S.clear_color = 0;
}

/* Flip with buf bound; say what the window was given. */
static void flip(int buf, int *was_shown, int *slot, int *was_paced)
{
    int s0 = shown, p0 = paced;
    S.color_offset = nv2a_gl_surf[buf].offset;
    S.surf_format = display_fmt;
    flip_stall();
    *was_shown = shown > s0;
    *slot = shown_slot;
    *was_paced = paced > p0;
}

static void frame(int buf, int scene, int *was_shown, int *slot, int *was_paced)
{
    int k;
    flip(buf, was_shown, slot, was_paced);
    draw(buf);                              /* the copy into the display buffer */
    clear_scratch();
    if (scene)
        for (k = 0; k < 300; k++) draw(SCRATCH);
}

int main(void)
{
    static const uint32_t offset[] = { 0x00100000u, 0x00200000u, 0x00300000u };
    int k, was_shown, slot, was_paced;
    for (k = A; k <= SCRATCH; k++) {
        nv2a_gl_surf[k].used = 1;
        nv2a_gl_surf[k].offset = offset[k];
        nv2a_gl_surf[k].w = 640; nv2a_gl_surf[k].h = 480;
        nv2a_gl_surf[k].fmt = k == SCRATCH ? scratch_fmt : display_fmt;
    }
    S.clip_w = 640; S.clip_h = 480;

    /* Frame 0's flip: nothing drawn yet, not even a copy. Held, and paced. */
    frame(A, 1, &was_shown, &slot, &was_paced);
    check(!was_shown && was_paced, "the first flip, with nothing drawn, was not held and paced");
    /* Frames 1 and 2 normal, 3 to 5 loading (copy, clear, no scene), 6 to 8 normal. */
    for (k = 1; k <= 8; k++) {
        int loading = k >= 3 && k <= 5;
        int copied = (k - 1) % 2 ? B : A;   /* the buffer the frame before copied into */
        frame(k % 2 ? B : A, !loading, &was_shown, &slot, &was_paced);
        if (k >= 4 && k <= 6)
            check(was_shown && slot == copied,
                  "a flip after a loading frame did not show the buffer it copied into");
        else
            check(was_shown && slot == copied,
                  "a flip after a normal frame did not show the buffer it copied into");
    }
    /* Frame 9's flip shows frame 8's copy; a second flip straight after it
     * has nothing drawn at all since. Held, and paced. */
    flip(B, &was_shown, &slot, &was_paced);
    check(was_shown && slot == A, "the flip after frame 8 did not show the buffer it copied into");
    flip(A, &was_shown, &slot, &was_paced);
    check(!was_shown && was_paced, "a flip with nothing drawn since the last was not held and paced");
    return failed;
}
