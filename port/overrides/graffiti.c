/* Graffiti: the spots, a graffiti mesh's draw, and random graffiti. Moved
 * from port/recomp_manual.c as it was. */

#include "overrides.h"
#include "random_graffiti.h"
#include "random_graffiti_kept.h"
#include "pad.h"

/* ---- graffiti spots ---------------------------------------------------------
 * sub_0003FEC0 is a graffiti spot's per-frame update (ecx = the spot; a
 * switch on +0x60). JSRF_SPOT_LOG=1: each spot the first time it updates --
 * its id (+0x58), state, the player's position then, and the floats of its
 * first 0xC0 bytes, to find where spots are -- and every change of state. */
/* A spot's descriptor: the graffiti manager at 0x2314B0 keeps them in a hash
 * table at +8 (bucket id & 0xFF, chained through +0x104, matched on +0x9C).
 * Its +0xA4 holds 3 bits per part (+0x98 parts): the design sprayed there, 7
 * for none; +0xA8 the same for the design being replaced; +0xA0 is set while
 * some part is still 7. sub_0003F9E0 draws the spot's graffiti mesh (+0x90)
 * from these, the arrows while +0xA0 is set. */
#define GRF_SPOT_STAGE   0x48u        /* a spot: its stage code, */
#define GRF_SPOT_4C      0x4Cu        /*   two words the log follows, whose meaning isn't known, */
#define GRF_SPOT_50      0x50u
#define GRF_SPOT_RECORD  0x54u        /*   -> its record, GRF_RECORD_SIZE bytes, */
#define GRF_SPOT_ID      0x58u        /*   its id, */
#define GRF_SPOT_NUMBER  0x5Cu        /*   its number on its stage, */
#define GRF_SPOT_STATE   0x60u        /*   its state (the update's switch), */
#define GRF_SPOT_SHAPE   0x8Cu        /*   -> its shape: a copy of its shape file's record, */
#define GRF_SPOT_MESH    0x90u        /*   its mesh */
#define GRF_SPOT_DUMPED  0xC0u        /* the spot's bytes its first line shows */
#define GRF_SPOT_READ    0x100u
#define GRF_RECORD_SIZE  0xB8u        /* a spot's record, and a part: the stride the update walks */
#define SPOT_DESCS       0x002314B8u  /* the graffiti manager's (0x2314B0) spot descriptors, a list a bucket, */
#define SPOT_DESC_BUCKET 0xFFu        /*   the id's low byte the bucket */
#define SPOT_CHAIN_MOST  256
#define DESC_PARTS       0x94u        /* a descriptor: -> its parts, GRF_RECORD_SIZE bytes each, */
#define DESC_PART_COUNT  0x98u        /*   how many, */
#define DESC_ID          0x9Cu        /*   its spot's id, */
#define DESC_UNSPRAYED   0xA0u        /*   set while some part is still unsprayed, */
#define DESC_DESIGNS     0xA4u        /*   3 bits a part: the design sprayed there, 7 none, */
#define DESC_REPLACED    0xA8u        /*   the same for the designs being replaced, */
#define DESC_B4          0xB4u        /*   words the log shows, whose meaning isn't known, */
#define DESC_B8          0xB8u
#define DESC_BC          0xBCu
#define DESC_C4          0xC4u
#define DESC_E4          0xE4u
#define DESC_FC          0xFCu
#define DESC_NEXT        0x104u       /*   -> the next in its bucket */
#define DESC_SIZE        0x110u
#define PART_TIMER       0x90u        /* a part: its timer, */
#define PART_AT          0xA0u        /*   where it is (its first bytes are a zone, as ZONE_) */
#define CHR_SPRAY_SPOT   0x2C0u       /* the player's: the spot it is spraying, */
#define CHR_DESIGN       0xC9Cu       /*   its design, */
#define CHR_438          0x438u       /*   and words the log shows, whose meaning isn't known */
#define CHR_44C          0x44Cu
#define CHR_450          0x450u
#define CHR_468          0x468u
#define CHR_CA0          0xCA0u
#define SPOT_SEEN        128
#define SPOT_TIMERS_SHOWN 10u
#define SPOT_PARTS_TESTED 16u
#define SPRAY_SAY_EVERY  2.0          /* seconds, while nothing changes */
#define SPRAY_FAR        1e9f         /* farther than any miss */
#define FLOAT_SHOWN_LO   1e-3f        /* a word shown as a float when it looks like one: */
#define FLOAT_SHOWN_HI   1e5f         /*   between these */
static uint32_t spot_desc(const uint8_t *m, uint32_t id)
{
    uint32_t e = *(const uint32_t *)(m + SPOT_DESCS + (id & SPOT_DESC_BUCKET) * 4u);
    int guard = 0;
    while (xbox_guest_span(e, DESC_SIZE) && guard++ < SPOT_CHAIN_MOST) {
        if (*(const uint32_t *)(m + e + DESC_ID) == id) return e;
        e = *(const uint32_t *)(m + e + DESC_NEXT);
    }
    return 0;
}
extern void sub_0003FEC0_gen(void);
void sub_0003FEC0(void)
{
    static int nseen;
    static uint32_t seen[SPOT_SEEN], st[SPOT_SEEN], d4c[SPOT_SEEN], d50[SPOT_SEEN];
    static uint32_t da0[SPOT_SEEN], da4[SPOT_SEEN], da8[SPOT_SEEN], de4[SPOT_SEEN];
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t spot = g_ecx;
    int k = -1, i;
    const int on = sw_given(SW_JSRF_SPOT_LOG);
    if (on && xbox_guest_span(spot, GRF_SPOT_READ)) {
        const uint32_t *w = (const uint32_t *)(m + spot);
        for (i = 0; i < nseen; i++) if (seen[i] == spot) { k = i; break; }
        if (k < 0 && nseen < SPOT_SEEN) {
            k = nseen++; seen[k] = spot; st[k] = w[GRF_SPOT_STATE / 4];
            d4c[k] = w[GRF_SPOT_4C / 4]; d50[k] = w[GRF_SPOT_50 / 4];
            recomp_log("[SPOT] t=%.1f new %08X id %08X state %u player (%.1f %.1f %.1f) |",
                    pad_now(), spot, w[GRF_SPOT_ID / 4], w[GRF_SPOT_STATE / 4],
                    s_player_pos[0], s_player_pos[1], s_player_pos[2]);
            for (i = 0; i < (int)(GRF_SPOT_DUMPED / 4); i++) {
                float f; memcpy(&f, &w[i], 4);
                if (w[i] && f == f && fabsf(f) > FLOAT_SHOWN_LO && fabsf(f) < FLOAT_SHOWN_HI)
                    recomp_log(" %02X=%.2f", i * 4, f);
                else if (w[i])
                    recomp_log(" %02X:%08X", i * 4, w[i]);
            }
            recomp_log("\n");
            /* Its record. */
            { uint32_t rec = w[GRF_SPOT_RECORD / 4];
              if (xbox_guest_span(rec, GRF_RECORD_SIZE)) {
                  const uint32_t *r = (const uint32_t *)(m + rec);
                  recomp_log("[SPOT]   record %08X:", rec);
                  for (i = 0; i < (int)(GRF_RECORD_SIZE / 4); i++) {
                      float f; memcpy(&f, &r[i], 4);
                      if (r[i] && f == f && fabsf(f) > FLOAT_SHOWN_LO && fabsf(f) < FLOAT_SHOWN_HI)
                          recomp_log(" %02X=%.2f", i * 4, f);
                      else if (r[i])
                          recomp_log(" %02X:%08X", i * 4, r[i]);
                  }
                  recomp_log("\n");
              } }
        }
    }
    sub_0003FEC0_gen();
    if (on && k >= 0) {
        const uint32_t *w = (const uint32_t *)(m + spot);
        if (w[GRF_SPOT_STATE / 4] != st[k] || w[GRF_SPOT_4C / 4] != d4c[k] || w[GRF_SPOT_50 / 4] != d50[k]) {
            recomp_log("[SPOT] t=%.1f %08X id %08X state %u -> %u, +4C %08X -> %08X, "
                    "+50 %08X -> %08X, player (%.1f %.1f %.1f)\n",
                    pad_now(), spot, w[GRF_SPOT_ID / 4], st[k], w[GRF_SPOT_STATE / 4], d4c[k], w[GRF_SPOT_4C / 4],
                    d50[k], w[GRF_SPOT_50 / 4],
                    s_player_pos[0], s_player_pos[1], s_player_pos[2]);
            st[k] = w[GRF_SPOT_STATE / 4]; d4c[k] = w[GRF_SPOT_4C / 4]; d50[k] = w[GRF_SPOT_50 / 4];
        }
        { uint32_t de = spot_desc(m, w[GRF_SPOT_ID / 4]);
          if (de) {
              const uint32_t *q = (const uint32_t *)(m + de);
              if (q[DESC_UNSPRAYED / 4] != da0[k] || q[DESC_DESIGNS / 4] != da4[k] || q[DESC_REPLACED / 4] != da8[k] ||
                  q[DESC_E4 / 4] != de4[k]) {
                  uint32_t np = q[DESC_PART_COUNT / 4], pa = q[DESC_PARTS / 4], i2;
                  recomp_log("[SPOT] t=%.1f desc %08X id %08X parts %u: A0 %u A4 %08X A8 %08X "
                          "B8 %08X BC %08X E4 %u FC %08X | spot +8C %08X +90 %08X | timers",
                          pad_now(), de, w[GRF_SPOT_ID / 4], np, q[DESC_UNSPRAYED / 4], q[DESC_DESIGNS / 4],
                          q[DESC_REPLACED / 4], q[DESC_B8 / 4], q[DESC_BC / 4], q[DESC_E4 / 4], q[DESC_FC / 4],
                          w[GRF_SPOT_SHAPE / 4], w[GRF_SPOT_MESH / 4]);
                  for (i2 = 0; i2 < np && i2 < SPOT_TIMERS_SHOWN
                       && xbox_guest_span(pa, i2 * GRF_RECORD_SIZE + GRF_RECORD_SIZE); i2++) {
                      const float *pf = (const float *)(m + pa + i2 * GRF_RECORD_SIZE);
                      recomp_log(" %.2f@(%.0f %.0f %.0f)", pf[PART_TIMER / 4], pf[PART_AT / 4], pf[PART_AT / 4 + 1],
                              pf[PART_AT / 4 + 2]);
                  }
                  recomp_log("\n");
                  da0[k] = q[DESC_UNSPRAYED / 4]; da4[k] = q[DESC_DESIGNS / 4]; da8[k] = q[DESC_REPLACED / 4];
                  de4[k] = q[DESC_E4 / 4];
              }
              /* The player's spray state against this spot (sub_0008D280
               * commits a part when the player is inside its six planes --
               * sub_0004A6F0, dot(plane point - P, normal) >= 0 for all six --
               * and the part does not already hold the player's design, CHR_DESIGN). */
              if (s_player_va) {
                  const uint32_t *pl = (const uint32_t *)(m + s_player_va);
                  const float *P = (const float *)(m + s_player_va + CHR_POSITION);
                  uint32_t np = q[DESC_PART_COUNT / 4], pa = q[DESC_PARTS / 4], i2, mask = 0;
                  static uint32_t lastkey[SPOT_SEEN]; static double lastt[SPOT_SEEN];
                  float best = SPRAY_FAR;
                  for (i2 = 0; i2 < np && i2 < SPOT_PARTS_TESTED && xbox_guest_span(pa, (i2 + 1) * GRF_RECORD_SIZE); i2++) {
                      const float *b = (const float *)(m + pa + i2 * GRF_RECORD_SIZE);
                      float worst = SPRAY_FAR; int j;
                      for (j = 0; j < ZONE_PLANES; j++) {
                          const float *nv = b + ZONE_NORMALS / 4 + j * 3;
                          float dx = b[j * 3] - P[0], dy = b[j * 3 + 1] - P[1], dz = b[j * 3 + 2] - P[2];
                          float dd = dx * nv[0] + dy * nv[1] + dz * nv[2];
                          if (dd < worst) worst = dd;
                      }
                      if (worst >= 0.0f) mask |= 1u << i2;
                      if (-worst < best) best = -worst;
                  }
                  if (pl[CHR_SPRAY_SPOT / 4] == w[GRF_SPOT_ID / 4] || mask) {
                      uint32_t key = mask ^ (pl[CHR_438 / 4] << 20) ^ (pl[CHR_SPRAY_SPOT / 4] << 8)
                                   ^ (q[DESC_DESIGNS / 4] * 31u);
                      double now = pad_now();
                      if (key != lastkey[k] || now - lastt[k] > SPRAY_SAY_EVERY) {
                          lastkey[k] = key; lastt[k] = now;
                          recomp_log("[SPRAY] t=%.2f spot %08X: player at (%.1f %.1f %.1f) +2C0 %08X +438 %u +44C %u "
                                  "+C9C %u +CA0 %u +450 %08X +468 %08X | inside mask %X (nearest miss %.1f) A4 %08X B4 %08X C4 %u\n",
                                  now, w[GRF_SPOT_ID / 4], P[0], P[1], P[2], pl[CHR_SPRAY_SPOT / 4], pl[CHR_438 / 4],
                                  pl[CHR_44C / 4], pl[CHR_DESIGN / 4], pl[CHR_CA0 / 4], pl[CHR_450 / 4], pl[CHR_468 / 4],
                                  mask, best, q[DESC_DESIGNS / 4], q[DESC_B4 / 4], q[DESC_C4 / 4]);
                      }
                  }
              }
          } }
    }
}


/* ---- a graffiti mesh's draw ---------------------------------------------------
 * sub_00042EE0 (ecx = the spot's mesh, spot +0x90) draws a sprayed spot: the
 * mesh's texture (+8: count, id) on stages 0-3, c0 = (256, 1, 0, 0.5), and per
 * part pair c12+ the fades (+0xC/+0x10 per part, 8 apart) and c22+ the design
 * offsets (+0x64/+0x68), then [0x1F90C4]->+0x58(dev, [0x1F90C8], +0, +4).
 * JSRF_GRF_LOG=1 prints what it drew with, at most once a second per mesh.
 *
 * Its one caller is the spot's own draw (sub_0003F9E0, the call at
 * 0x0003FB7D), with the spot still in esi, which has just written the
 * mesh's layers from the spot's record. With random graffiti on, the mesh's
 * texture id and its layers' words are, for this draw, the ones the spot's
 * design takes (random_graffiti_spot), and the game's own again after it:
 * the game's code looks the id up and binds what it finds, as it does its
 * own. Where the spot has another tagger's layer too, the game's function
 * is run twice, once for each sheet, the first with the depth test the
 * draw gives (random_graffiti.h, RG_Z_LESS), set on the game's device as
 * the game sets it and put back after. The game's function sets no depth
 * test of its own (none of its calls is the device's slot 0x134), so the
 * spot's draw's own holds for the second.
 *
 * The spot's key in the save, its stage code and its number on the stage
 * (as its constructor writes them, 0x0003F53E and 0x0003F551), and its size,
 * its shape's type (the word the loader picks the spot's sheet by, 0x000309BE
 * on), go with it, for its kept tag. */
#define GRF_SPOT_DRAW_RA  0x0003FB82u  /* the spot's draw's call's return */
#define GRF_SHAPE_SIZE    0x08u        /* the shape's type: 0 SS to 4 XL, 5 a picture of its own */
#define GRF_MESH_TEXTURES 0x08u        /* the mesh's textures: a count, then the ids */
/* The game's device's depth test set to func for a spot's draw: 0 when it
 * isn't the game's code to call. */
static int grf_depth_test(uint32_t func)
{
    const uint32_t dev = MEM32(GAME_DEVICE);
    uint32_t a[2];
    a[0] = dev; a[1] = func;
    return dev && prompt_device(dev, DEV_Z_FUNC, GRF_SPOT_DRAW_RA, 2, a);
}
#define GRF_SEEN          32           /* the meshes [GRF] follows */
#define D3D_TEX_READ      0x20u        /* a D3D texture's words logged: common, data, lock, format, size */
#define GRF_FX            0x00251D7Cu  /* -> an effects object, two of whose words the log shows: */
#define GRF_FX_544        0x544u       /*   their meaning isn't known */
#define GRF_FX_56C        0x56Cu
#define GRF_FX_READ       0x580u
#define GRF_DRAWER        0x001F90C4u  /* -> the meshes' drawer: its vtable's GRF_DRAWER_DRAW draws */
#define GRF_DRAWER_ARG    0x001F90C8u  /* the draw's second argument (a vertex buffer, as far as is known) */
#define GRF_DRAWER_DRAW   0x58u
#define GRF_DRAWS         0x00251D40u  /* the draws the game has counted */
extern void sub_00042EE0_gen(void);
void sub_00042EE0(void)
{
    const int on = sw_given(SW_JSRF_GRF_LOG);
    static uint32_t seen[GRF_SEEN]; static double when[GRF_SEEN]; static int nseen;
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    uint32_t mesh = g_ecx;
    {
        RANDOM_GRAFFITI_DRAW draw;
        const uint32_t spot = g_esi;
        uint32_t tex = 0, id = 0, passes = 0, was[RG_PARTS][4], pass, b;
        if (random_graffiti_on() && GARG(0) == GRF_SPOT_DRAW_RA && xbox_guest_span(spot, RG_SPOT_SPAN)
         && xbox_guest_span(mesh, RG_SPOT_SPAN) && MEM32(spot + GRF_SPOT_MESH) == mesh)
            tex = adx_word(mesh + GRF_MESH_TEXTURES);
        if (tex && adx_word(tex)) {
            const uint32_t shape = MEM32(spot + GRF_SPOT_SHAPE);
            const uint32_t size = xbox_guest_span(shape, GRF_SHAPE_SIZE + 4u)
                                ? MEM32(shape + GRF_SHAPE_SIZE) : RG_NO_KEY;
            id = adx_word(tex + 4);
            passes = random_graffiti_spot(m, MEM32(spot + GRF_SPOT_ID), id, mesh, MEM32(spot + GRF_SPOT_STAGE),
                                          MEM32(spot + GRF_SPOT_NUMBER), size, pad_now(), &draw);
        }
        if (!passes) {
            sub_00042EE0_gen();
        } else {
            for (b = 0; b < draw.parts; b++) {
                was[b][0] = MEM32(mesh + RG_MESH_SHOWN + 8u * b);
                was[b][1] = MEM32(mesh + RG_MESH_SHOWN + 8u * b + 4u);
                was[b][2] = MEM32(mesh + RG_MESH_ROW + 8u * b);
                was[b][3] = MEM32(mesh + RG_MESH_ROW + 8u * b + 4u);
            }
            for (pass = 0; pass < passes; pass++) {
                const uint32_t zfunc = MEM32(RS_ZFUNC);
                int set = 0;
                for (b = 0; b < draw.parts; b++) {
                    MEM32(mesh + RG_MESH_SHOWN + 8u * b) = draw.layer[pass][b][0];
                    MEM32(mesh + RG_MESH_SHOWN + 8u * b + 4u) = draw.layer[pass][b][1];
                    MEM32(mesh + RG_MESH_ROW + 8u * b) = draw.layer[pass][b][2];
                    MEM32(mesh + RG_MESH_ROW + 8u * b + 4u) = draw.layer[pass][b][3];
                }
                MEM32(tex + 4) = draw.texture[pass];
                if (draw.depth_test[pass] && draw.depth_test[pass] != zfunc)
                    set = grf_depth_test(draw.depth_test[pass]);
                if (pass + 1u < passes)     /* a draw before the last: the game's function, called again */
                    guest_call_cdecl(sub_00042EE0_gen, GRF_SPOT_DRAW_RA, 0, NULL);
                else
                    sub_00042EE0_gen();
                if (set)                    /* the game's own test back */
                    grf_depth_test(zfunc);
            }
            for (b = 0; b < draw.parts; b++) {
                MEM32(mesh + RG_MESH_SHOWN + 8u * b) = was[b][0];
                MEM32(mesh + RG_MESH_SHOWN + 8u * b + 4u) = was[b][1];
                MEM32(mesh + RG_MESH_ROW + 8u * b) = was[b][2];
                MEM32(mesh + RG_MESH_ROW + 8u * b + 4u) = was[b][3];
            }
            MEM32(tex + 4) = id;
        }
    }
    if (!on || !xbox_guest_span(mesh, RG_SPOT_SPAN)) return;
    {
        const uint32_t *w = (const uint32_t *)(m + mesh);
        double now = pad_now();
        int k = -1, i;
        for (i = 0; i < nseen; i++) if (seen[i] == mesh) { k = i; break; }
        if (k < 0) { if (nseen >= GRF_SEEN) return; k = nseen++; seen[k] = mesh; when[k] = -9; }
        if (now - when[k] < 1.0) return;
        when[k] = now;
        recomp_log("[GRF] t=%.2f mesh %08X: +0 %08X +4 %08X +8 %08X", now, mesh, w[0], w[1], w[2]);
        if (xbox_guest_span(w[2], 16u)) {
            const uint32_t *tl = (const uint32_t *)(m + w[2]);
            recomp_log(" (texlist n=%u id %08X %08X)", tl[0], tl[1], tl[2]);
        }
        for (i = 0; i < 2; i++) {
            uint32_t o = w[i];
            if (xbox_guest_span(o, D3D_TEX_READ)) {
                const uint32_t *b = (const uint32_t *)(m + o);
                recomp_log(" | +%d-> %08X %08X %08X %08X %08X", i * 4, b[0], b[1], b[2], b[3], b[4]);
            }
        }
        { uint32_t t = *(const uint32_t *)(m + GAME_STAGE0_SET);
          /* A handle into the title's own table: its SetTexture (0x14FDE0)
           * passes the table's texture for the handle to D3DDevice_SetTexture
           * when the handle is below the count. */
          uint32_t tab = *(const uint32_t *)(m + TEX_TABLE), cnt = *(const uint32_t *)(m + TEX_TABLE_COUNT);
          recomp_log(" | stage0 handle %u (table %08X n %u)", t, tab, cnt);
          if (t < cnt && xbox_guest_span(tab, 4u * cnt)) {
              uint32_t tx = *(const uint32_t *)(m + tab + 4u * t);
              recomp_log(" -> D3D tex %08X", tx);
              if (xbox_guest_span(tx, D3D_TEX_READ)) {
                  const uint32_t *b = (const uint32_t *)(m + tx);
                  recomp_log(" = common %08X data %08X lock %08X format %08X size %08X", b[0], b[1], b[2], b[3], b[4]);
              }
          } }
        { uint32_t r = *(const uint32_t *)(m + GRF_FX);
          if (xbox_guest_span(r, GRF_FX_READ))
              recomp_log(" | fx %08X/%08X", *(const uint32_t *)(m + r + GRF_FX_544), *(const uint32_t *)(m + r + GRF_FX_56C));
          recomp_log(" dev %08X vb? %08X draws %u", *(const uint32_t *)(m + GRF_DRAWER),
                  *(const uint32_t *)(m + GRF_DRAWER_ARG), *(const uint32_t *)(m + GRF_DRAWS));
          { uint32_t d = *(const uint32_t *)(m + GAME_DEVICE), d2 = *(const uint32_t *)(m + GRF_DRAWER);
            if (xbox_guest_span(d, 8u)) {
                uint32_t vt = *(const uint32_t *)(m + d);
                if (xbox_guest_span(vt, DEV_STAGE_OPS + 8u))
                    recomp_log(" | d3d %08X vt %08X +144 %08X", d, vt, *(const uint32_t *)(m + vt + DEV_SET_TEXTURE));
            }
            if (xbox_guest_span(d2, 8u)) {
                uint32_t vt = *(const uint32_t *)(m + d2);
                if (xbox_guest_span(vt, GRF_DRAWER_DRAW + 8u))
                    recomp_log(" | drawer vt %08X +58 %08X", vt, *(const uint32_t *)(m + vt + GRF_DRAWER_DRAW));
            } } }
        recomp_log("\n[GRF]   parts (fadeA fadeB | offA offB):");
        for (i = 0; i < (int)RG_PARTS; i++) {
            float a, b2, c, d;
            memcpy(&a, m + mesh + RG_MESH_SHOWN + 4 + i * 8, 4); memcpy(&b2, m + mesh + RG_MESH_SHOWN + i * 8, 4);
            memcpy(&c, m + mesh + RG_MESH_ROW + 4 + i * 8, 4); memcpy(&d, m + mesh + RG_MESH_ROW + i * 8, 4);
            recomp_log(" %d:%.2f %.2f|%.2f %.2f", i, a, b2, c, d);
        }
        recomp_log("\n");
    }
}


/* ---- random graffiti (random_graffiti.h) ------------------------------------
 * The graffiti sheet's builder (resource 0x19) starts at sub_0002D240 (ecx =
 * the holder, one argument: the build's mode), and asks the progress object
 * (ecx = 0x1EFFB0) which design fills a row's place for a size with
 * sub_0003A820(row, size, set), and whether that choice is one of the
 * player's own with sub_0003A870(row, size, set). Gameplay > Graffiti >
 * Random graffiti answers the builder's calls from the designs it draws: for
 * the player's row in a build of the game's own sheet, and for every row in
 * a build of another set's, whose sheet is all the player's. Every other
 * call, the garage's menu's among them, runs the game's function. A drawn
 * design that is one of the player's own is answered as the game answers
 * the garage's choice of one: its slot, and 1 (Gameplay > Graffiti >
 * Designs). The builder reads it from its save itself (sub_0002D570), and
 * the player's own are found at the first area's load that wants them, and
 * again after the garage's builds, by that reader's own first steps
 * (rg_own_header). Where the read fails, the builder writes a stand-in
 * design over the progress object's choice, sub_0003A7F0(row, size, value,
 * set) and the own flag after it, sub_0003A840, and raises its notice
 * (builder +0x18A4, read at 0x0002E110). For a place the feature answered,
 * the garage's choice is not the builder's to change: both writes are held
 * back and the notice put down, unless a read of the game's own choice
 * failed in the build as well (random_graffiti_unread).
 *
 * The game builds the sheet at Load Game and around the garage only. For new
 * designs at each area's load, the mission flow's step that asks for the
 * sheet's textures (sub_0004AC00, ecx = the flow: state 5 of its table at
 * 0x1F9888) is held while the feature lets the sheet and its textures go and
 * asks the holder for the build, with the game's own calls, as its scene
 * task does on the way to the garage (0x0004F143 to 0x0004F190); the step
 * then finds no textures and asks for the new ones, as it does after a
 * garage visit.
 *
 * For a design for each spot the step is held through a build for each set
 * drawn, the game's own sheet's last. The builder has one sheet in memory at
 * a time (the megabyte at [0x230DBC]: 1024 x 1024, DXT) and writes it to its
 * file (sub_0002D8D0, sub_0002D950: the overrides are known bug 24's, above).
 * Where the build is one of the other sets', the sheet is first made a
 * texture of its own (rg_sheet), with the game's own call for making a
 * sheet's texture, sub_0006E660(ecx = the texture manager; which of the two,
 * the sheet's bytes): it takes the id from a table of the two (0x20CC40),
 * which holds the feature's id for the length of the call. The game lets the
 * sheet's two textures go in sub_0002D040 (resource 0x1A's letting go, ecx =
 * the holder, one argument), and the others go there too, by the manager's
 * own sub_0006E7B0(id). A spot's draw is told which to use in sub_00042EE0's
 * override, above.
 *
 * A graffiti soul's design is marked as got by sub_00039E80(design) (ecx =
 * the progress object), which the soul's own end calls (sub_00042A30, the
 * call at 0x00042A67) as the pickup's animation ends. After it the sheets
 * are built again in play, from the holder's update (sub_00025310, ecx = the
 * holder: a step of the command it serves, if any), which is where the
 * holder is found free: a build is asked for there and the update's own
 * function run until the build is done, so that the holder is never busy
 * when the game's flows next ask it (24 of their 40 asks don't look whether
 * the ask was taken). Each sheet is made a texture again in its place by the
 * same call, sub_0006E660, which makes the texture in the place the id has
 * (the device's own call lets the place's old texture go first).
 *
 * The kept tags go with the save's three slots of progress, in a file in the
 * save's own folder (port/random_graffiti_kept.h). The save menu (ecx = its
 * object; the save buffer at +0x678 holds a header and the three slots, a
 * pointer to each at +0x67C) loads a slot into the progress object with
 * sub_00067940(slot), which gives 0 when it could (sub_0003A920's 0 after
 * the whole copy; at 0x00067FA9 the save menu goes on to its state 7 with 0,
 * and with 1 shows a notice and goes back to state 3) and 1 when it
 * couldn't, and saves to one with sub_000678D0(slot) and then writes the
 * file with sub_000678B0(), which gives 1 when it could (sub_00046E20's 1,
 * after the write) and 0 when it couldn't (its one call of each, 0x00067FA4,
 * 0x00067F15 and 0x00067F1C): the load, and the write after a save to a
 * slot, tell random_graffiti_slot, with the kept tags' file's path in the
 * save's folder, found as the save menu's own read finds it (rg_kept_path).
 *
 * Roboy's test runs, and the title scene's other trips away from the story
 * (its states 0x21, 0x25 and 0x29, from 0x0007CB10, 0x0007CC80 and
 * 0x0007CDE0), copy the save's progress aside with sub_0003B680 (ecx = the
 * progress object: its +4 on to its +0x350C, 0xD42 words), reset the object
 * to a new game's with sub_0003AED0 (through sub_0003B420, sub_0003B5A0 or
 * sub_0003B640, which keep a little of it), and copy the save's back at the
 * end with sub_0003B6A0, sub_0003B6F0 or sub_0003B790. The title's New Game
 * calls sub_0003AED0 too (0x0007C1FA, 0x0007C3A3), and so does the object's
 * making at start (0x0018AD65). Each tells random_graffiti_trip, by an
 * entry hook: the game's own code runs after it, as it is.
 *
 * Nothing is wrong in these functions, and nothing in the recompiler, the
 * runtime or the device models is being made up for: the recompiled code is
 * the game's own, and runs whenever the feature has no answer. This is a
 * feature in the game's own logic: the builder's two questions are where a
 * row's design is decided, the flow's step is where the game itself loads a
 * newly built sheet, the builder's write is where a sheet is whole, and the
 * textures' letting go is where the game is done with them, and the save
 * menu's load of a slot and its write of the file are where a slot's
 * progress becomes the play's and the play's is kept, and a trip's copy,
 * reset and copy back are where the progress object stops and starts being
 * the save's, so that is where each is hooked (docs/project-rules.md, Where
 * code goes 6). */
#define RG_FLOW_FILE      0x1040u      /* the flow's mission's file */
#define RG_FILE_SHEETS    0x1Cu        /* its word the flow asks for the sheet's textures with */
#define RG_HOLDER_STAGES  0x1C4u       /* the holder's loaded stages, a list (sub_000360B0 walks it) */
#define RG_LOADED_RA      0x0004AC14u  /* the flow's own "are the textures loaded" call's return */
#define RG_LET_GO_RA      0x0004F14Cu  /* the scene task's own letting go's return (its call at 0x0004F147) */
#define RG_ASK_RA         0x0004F195u  /* ... and its ask's (its call at 0x0004F190) */
#define RG_BUILT_SHEET    0x00230DBCu  /* -> the sheet the builder is on */
#define RG_SHEET_IDS      0x0020CC40u  /* the two ids sub_0006E660 makes a sheet's texture under */
#define RG_MAKE_RA        0x0002D10Du  /* the game's own making of the first sheet's texture's return */
#define RG_MAKE_RA_XL     0x0002D1A9u  /* ... and of the second's */
#define RG_FREE_RA        0x0002D059u  /* the game's own letting go of a sheet's texture's return */
#define RG_SOUL_RA        0x00042A6Cu  /* the soul's end's marking of its design's return */
#define RG_UPDATE_RA      0x00025310u  /* for the holder's update run from here: its own address, as the game
                                        * calls it by its table (0x001C4F6C) and has no call to copy */
#define RG_NOTICE         0x18A4u      /* the builder's: a read failed, its notice to be raised */
#define RG_SAVE_NAME      0x00230D9Cu  /* the save's name, as the reader's name writer leaves it */
#define RG_SAVE_FILE      0x001EE530u  /* -> the save's file's name, which the reader adds to the save's path */
#define RG_NAME_RA        0x0002D593u  /* the reader's own calls' returns: the save's name written, */
#define RG_OPEN_SAVE_RA   0x0002D5B6u  /* ... the save opened as existing (XCreateSaveGame, OPEN_EXISTING), */
#define RG_OPEN_FILE_RA   0x0002D614u  /* ... its file opened, */
#define RG_FILE_SIZE_RA   0x0002D62Au  /* ... its length, */
#define RG_READ_RA        0x0002D66Au  /* ... its header read */
#define RG_CLOSE_RA       0x0002D7A4u  /* ... and the file closed */
#define RG_PATH_BYTES     0x104u       /* the save's path, as the reader asks for it */
#define RG_HEADER_BYTES   0x10u        /* an own design's header: its first byte the size */
#define RG_OWN_SCRATCH    0x140u       /* the root, the path with the file's name, the length's high word,
                                        * the bytes read and the header, on the guest's stack */
#define RG_GAME_SAVE      0x001F9678u  /* the game's own save's name, as the save menu opens it (0x00046A8A) */
#define RG_GAME_OPEN_RA   0x00046AA5u  /* ... its own open of it's return (XCreateSaveGame, at 0x00046AA0) */
#define RG_KEPT_SCRATCH   0x120u       /* the root and the save's path, on the guest's stack */
#define RG_FILE_NAME      32u          /* the save's file's name (RG_SAVE_FILE), its 0 included */
#define XAPI_SHARE_READ   1u           /* the XDK's CreateFile: FILE_SHARE_READ */
#define XAPI_OPEN_EXISTING 3u          /* CreateFile's and XCreateSaveGame's OPEN_EXISTING (NT's numbering differs) */
#define XAPI_NO_HANDLE    0xFFFFFFFFu  /* INVALID_HANDLE_VALUE */
/* The game's texture memory: the contiguous memory less the GPU's
 * instance memory, which the runtime keeps off the top. */
#define RG_TEXTURE_MEMORY (XBOX_CONTIG_SIZE - XBOX_GPU_INSTANCE_DEFAULT)
extern uint32_t xbox_ContiguousAllocatedBytes(void);    /* how far into it anything was ever handed out */
extern void sub_00025310_gen(void);
extern void sub_0002D040_gen(void);
extern void sub_0002D240_gen(void);
extern void sub_00039E80_gen(void);
extern void sub_0003A820_gen(void);
extern void sub_0003A870_gen(void);
extern void sub_0004AC00_gen(void);
extern void sub_0006E660(void);
extern void sub_0006E7B0(void);
extern void sub_0003A7F0_gen(void);
extern void sub_0003A840_gen(void);
extern void sub_00067940_gen(void);
extern void sub_000678D0_gen(void);
extern void sub_000678B0_gen(void);
extern void sub_0002D480(void);
extern void sub_00145585(void);
extern void sub_001455A3(void);
extern void sub_00145F8B(void);
extern void sub_001463C6(void);
extern void sub_00146FA7(void);
/* The builder's start: its mode says whose sheet it builds. */
void sub_0002D240(void)
{
    random_graffiti_build(GARG(1));
    sub_0002D240_gen();
}
/* Which design: the drawn one, to the builder. In another set's sheet a
 * size with none unlocked has the garage's design in every row: the game's
 * own answer for the player's row. */
void sub_0003A820(void)
{
    int design = random_graffiti_design((const uint8_t *)g_xbox_mem_offset, GARG(0), GARG(1),
                                        GARG(2), GARG(3), pad_now());
    if (design == RG_AS_ROW_0) GARG(1) = 0;
    if (design < 0) { sub_0003A820_gen(); return; }
    g_eax = RG_IS_OWN(design) ? (uint32_t)design - RG_OWN : (uint32_t)design;
    g_esp += 16;        /* ret 0xC: the return address and the three arguments */
}
/* Whether the choice is one of the player's own: 1 for a drawn design that
 * is. */
void sub_0003A870(void)
{
    int design = random_graffiti_design((const uint8_t *)g_xbox_mem_offset, GARG(0), GARG(1),
                                        GARG(2), GARG(3), pad_now());
    if (design == RG_AS_ROW_0) GARG(1) = 0;
    if (design < 0) { sub_0003A870_gen(); return; }
    g_eax = RG_IS_OWN(design) ? 1u : 0u;
    g_esp += 16;        /* ret 0xC: the return address and the three arguments */
}
/* The builder's stand-in for a design it couldn't read, written over the
 * progress object's choice, and the own flag after it: held back for a
 * place the feature answered, with the notice the builder has just raised
 * for it put down unless it stands for a read of the game's own as well.
 * The builder is in esi at both of its calls. */
void sub_0003A7F0(void)
{
    const int done = random_graffiti_unread(GARG(0), GARG(1), GARG(2), GARG(4), GARG(3), pad_now());
    if (done == RG_UNREAD_GAME) { sub_0003A7F0_gen(); return; }
    if (done == RG_UNREAD_HELD && xbox_guest_span(g_esi, RG_NOTICE + 4u))
        MEM32(g_esi + RG_NOTICE) = 0;
    g_esp += 20;        /* ret 0x10: the return address and the four arguments */
}
void sub_0003A840(void)
{
    if (random_graffiti_unread(GARG(0), GARG(1), GARG(2), GARG(4), GARG(3), pad_now()) == RG_UNREAD_GAME) {
        sub_0003A840_gen();
        return;
    }
    g_esp += 20;        /* ret 0x10: the return address and the four arguments */
}
/* The player's own design in a slot, as the builder's reader opens it, with
 * its own calls: the save's name, the save opened as existing (nothing is
 * made where there is none), the file's name added to its path as the
 * reader adds it, the file opened, its length, its header. The header's
 * first byte, with *length the file's, or -1 where any step fails. */
static int rg_own_header(uint32_t slot, uint32_t *length)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    const uint32_t esp = g_esp, file = adx_word(RG_SAVE_FILE);
    uint32_t root, path, high, got, header, handle, low, n, k, a[7];
    int size = -1;

    *length = 0;
    if (!xbox_guest_span(file, RG_FILE_NAME))
        return -1;
    g_esp -= RG_OWN_SCRATCH;
    root = g_esp;
    path = root + 4u;
    high = path + RG_PATH_BYTES + RG_FILE_NAME;
    got = high + 4u;
    header = got + 4u;
    memcpy(m + root, "U:\\", 4);
    a[0] = slot;
    guest_call_cdecl(sub_0002D480, RG_NAME_RA, 1, a);
    a[0] = root; a[1] = RG_SAVE_NAME; a[2] = XAPI_OPEN_EXISTING; a[3] = 0; a[4] = path; a[5] = RG_PATH_BYTES;
    m[path] = 0;
    if (guest_call_cdecl(sub_00146FA7, RG_OPEN_SAVE_RA, 6, a) != 0) {
        g_esp = esp;
        return -1;
    }
    for (n = 0; n < RG_PATH_BYTES && m[path + n]; n++)
        ;
    for (k = 0; k < RG_FILE_NAME - 1u && m[file + k]; k++)
        m[path + n + k] = m[file + k];
    m[path + n + k] = 0;
    a[0] = path; a[1] = XBOX_GENERIC_READ; a[2] = XAPI_SHARE_READ; a[3] = 0;
    a[4] = XAPI_OPEN_EXISTING; a[5] = XBOX_FILE_ATTRIBUTE_NORMAL; a[6] = 0;
    handle = guest_call_cdecl(sub_001455A3, RG_OPEN_FILE_RA, 7, a);
    if (handle == XAPI_NO_HANDLE) {
        g_esp = esp;
        return -1;
    }
    MEM32(high) = 0;
    a[0] = handle; a[1] = high;
    low = guest_call_cdecl(sub_001463C6, RG_FILE_SIZE_RA, 2, a);
    if (!MEM32(high) && low >= RG_HEADER_BYTES) {
        MEM32(got) = 0;
        a[0] = handle; a[1] = header; a[2] = RG_HEADER_BYTES; a[3] = got; a[4] = 0;
        if (guest_call_cdecl(sub_00145F8B, RG_READ_RA, 5, a) && MEM32(got) == RG_HEADER_BYTES) {
            size = m[header];
            *length = low;
        }
    }
    a[0] = handle;
    guest_call_cdecl(sub_00145585, RG_CLOSE_RA, 1, a);
    g_esp = esp;
    return size;
}
/* The kept tags' file in the game's own save's folder, its path on the
 * host: the save opened as existing, as the save menu opens it to read it
 * (sub_00046A60; nothing is made where there is none), and the file's name
 * added to the folder's path it gives. "" where there is no save yet. */
static void rg_kept_path(char *out, size_t n)
{
    uint8_t *m = (uint8_t *)g_xbox_mem_offset;
    const uint32_t esp = g_esp;
    uint32_t root, path, k, a[6];
    char guest[RG_PATH_BYTES + sizeof RG_KEPT_FILE + 2];

    out[0] = 0;
    g_esp -= RG_KEPT_SCRATCH;
    root = g_esp;
    path = root + 4u;
    memcpy(m + root, "U:\\", 4);
    m[path] = 0;
    a[0] = root; a[1] = RG_GAME_SAVE; a[2] = XAPI_OPEN_EXISTING; a[3] = 0; a[4] = path; a[5] = RG_PATH_BYTES;
    if (guest_call_cdecl(sub_00146FA7, RG_GAME_OPEN_RA, 6, a) == 0) {
        for (k = 0; k < RG_PATH_BYTES - 1u && m[path + k]; k++)
            guest[k] = (char)m[path + k];
        if (k && guest[k - 1] != '\\')
            guest[k++] = '\\';
        memcpy(guest + k, RG_KEPT_FILE, sizeof RG_KEPT_FILE);
        if (!random_graffiti_host_path(guest, out, (uint32_t)n))
            out[0] = 0;
    }
    g_esp = esp;
}
/* The save menu loads a slot into the progress object: its kept tags too,
 * where it could (0, as the game has it; 1 is the slot refused). */
void sub_00067940(void)
{
    const uint32_t slot = GARG(1);
    char file[1024];

    sub_00067940_gen();
    if (g_eax != 0 || !random_graffiti_on()) return;
    rg_kept_path(file, sizeof file);
    random_graffiti_slot((const uint8_t *)g_xbox_mem_offset, slot, 0, file, pad_now());
}
/* The save menu saves the progress object to a slot, and then writes the
 * file: the play's kept tags are the slot's once the file is written. */
static int s_rg_saving = -1;
void sub_000678D0(void)
{
    s_rg_saving = (int)GARG(1);
    sub_000678D0_gen();
}
void sub_000678B0(void)
{
    const int slot = s_rg_saving;
    char file[1024];

    s_rg_saving = -1;
    sub_000678B0_gen();
    if (g_eax == 0 || slot < 0 || !random_graffiti_on()) return;    /* 1 is written */
    rg_kept_path(file, sizeof file);
    random_graffiti_slot((const uint8_t *)g_xbox_mem_offset, (uint32_t)slot, 1, file, pad_now());
}
/* The texture manager lets a texture go, by its own call. */
static void rg_free(uint32_t id)
{
    const uint32_t sv_ecx = g_ecx, a[1] = { id };
    g_ecx = RG_TEXTURES;
    guest_call_cdecl(sub_0006E7B0, RG_FREE_RA, 1, a);
    g_ecx = sv_ecx;
}
/* The builder is about to write the sheet it has built: for a build that is
 * one of the other sets', a texture of its own is made of it first, and for
 * any build in play the sheet's texture is made again in its place. The
 * game's call takes a node of the manager's and a place without asking
 * whether there is one, so that is asked here; and it doesn't say whether the
 * device made the texture, so the device's own table is read after it, and
 * the place given back where it made none (but for the game's own two, which
 * are the game's to let go). */
void rg_sheet(uint32_t sheet)
{
    const uint8_t *m = (const uint8_t *)g_xbox_mem_offset;
    const uint32_t id = random_graffiti_sheet(m, sheet);
    uint32_t bytes, sv_ecx, was, a[2];
    int place;

    if (!id) return;
    bytes = adx_word(RG_BUILT_SHEET);
    if (!xbox_guest_span(bytes, RG_SHEET_BYTES)) {
        random_graffiti_made(id, RG_NO_SHEET, pad_now());
        return;
    }
    if (random_graffiti_texture(m, id) < 0 && !random_graffiti_places(m)) {
        random_graffiti_made(id, RG_NO_PLACE, pad_now());
        return;
    }
    sv_ecx = g_ecx;
    was = MEM32(RG_SHEET_IDS + sheet * 4u);
    MEM32(RG_SHEET_IDS + sheet * 4u) = id;
    a[0] = sheet;
    a[1] = bytes;
    g_ecx = RG_TEXTURES;
    guest_call_cdecl(sub_0006E660, sheet ? RG_MAKE_RA_XL : RG_MAKE_RA, 2, a);
    g_ecx = sv_ecx;
    MEM32(RG_SHEET_IDS + sheet * 4u) = was;
    place = random_graffiti_texture(m, id);
    if (place >= 0 && ((uint32_t)place >= RG_TM_PLACE_COUNT
                       || !adx_word(adx_word(TEX_TABLE) + (uint32_t)place * 4u))) {
        if (id >= RG_OWN_TEXTURE) rg_free(id);
        place = RG_NOT_MADE;
    }
    random_graffiti_made(id, place < 0 ? RG_NOT_MADE : place, pad_now());
}
/* The sheet's two textures let go: the other sets' go with them. */
void sub_0002D040(void)
{
    sub_0002D040_gen();
    if (random_graffiti_on()) {
        uint32_t n;
        for (n = RG_SHEETS; n < RG_SETS * RG_SHEETS; n++)
            if (random_graffiti_texture((const uint8_t *)g_xbox_mem_offset, RG_OWN_TEXTURE + n) >= 0)
                rg_free(RG_OWN_TEXTURE + n);
        random_graffiti_let_go();
    }
}
/* The holder, as an area's load asks it: with the game's own calls. */
static int rg_busy(void)
{
    const uint32_t holder = disp_holder();
    return holder && MEM32(holder + DISP_BUSY);
}
static void rg_let_go(uint32_t resource, uint32_t word)
{
    const uint32_t a[2] = { resource, word };
    guest_call_cdecl(sub_00025740, RG_LET_GO_RA, 2, a);
}
static int rg_ask(uint32_t resource, uint32_t word)
{
    const uint32_t a[2] = { resource, word };
    return guest_call_cdecl(sub_000256A0, RG_ASK_RA, 2, a) != 0;
}
static uint32_t rg_unused(void)
{
    const uint32_t used = xbox_ContiguousAllocatedBytes();
    return used < RG_TEXTURE_MEMORY ? RG_TEXTURE_MEMORY - used : 0;
}
static void rg_step(void)
{
    const uint32_t sv_ecx = g_ecx;
    g_ecx = disp_holder();
    guest_call_cdecl(sub_00025310_gen, RG_UPDATE_RA, 0, NULL);
    g_ecx = sv_ecx;
}
static const RANDOM_GRAFFITI_GAME k_rg_game = { rg_busy, rg_let_go, rg_ask, rg_unused, rg_step,
                                                rg_own_header };
/* A graffiti soul's design marked as got: by the soul's own end, and not by
 * the game's loops that mark many at once (0x0011ABAC and on). */
void sub_00039E80(void)
{
    const uint32_t from = GARG(0), design = GARG(1);
    sub_00039E80_gen();
    if (from == RG_SOUL_RA) random_graffiti_soul(design, pad_now());
}
/* The holder's update: after it, a soul's builds in play. */
void sub_00025310(void)
{
    const uint32_t holder = g_ecx;
    sub_00025310_gen();
    if (random_graffiti_on() && holder && holder == disp_holder())
        random_graffiti_play(&k_rg_game, (const uint8_t *)g_xbox_mem_offset, pad_now());
}
/* The flow's step that asks for the sheet's textures. */
void sub_0004AC00(void)
{
    const uint32_t flow = g_ecx, holder = disp_holder();
    const uint32_t file = MEM32(flow + RG_FLOW_FILE);

    if (random_graffiti_on() && holder && file) {
        const uint32_t a[2] = { RG_SHEET_TEXTURES, MEM32(file + RG_FILE_SHEETS) };
        int loaded = guest_call_cdecl(sub_000256C0, RG_LOADED_RA, 2, a) != 0;
        if (!random_graffiti_area(&k_rg_game, (const uint8_t *)g_xbox_mem_offset, loaded,
                                  MEM32(holder + RG_HOLDER_STAGES) != 0, MEM32(file), pad_now())) {
            g_esp += 4;     /* ret: the step is held this pass */
            return;
        }
    }
    sub_0004AC00_gen();
}
/* A trip away from the story: the save's progress copied aside, the
 * progress object reset, and the save's copied back. */
void sub_0003B680_enter(void) { random_graffiti_trip(RG_TRIP_START, pad_now()); }
void sub_0003AED0_enter(void) { random_graffiti_trip(RG_TRIP_RESET, pad_now()); }
void sub_0003B6A0_enter(void) { random_graffiti_trip(RG_TRIP_END, pad_now()); }
void sub_0003B6F0_enter(void) { random_graffiti_trip(RG_TRIP_END, pad_now()); }
void sub_0003B790_enter(void) { random_graffiti_trip(RG_TRIP_END, pad_now()); }

