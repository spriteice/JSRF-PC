/* Run with: python tests/prompt_buttons/run.py
 *
 * The message boxes' A and B drawn flat (port/prompt_buttons.c), without the
 * game: a made-up display set's table of models, the matrix stack's top,
 * nodes and D3D's push buffer in a buffer that stands in for guest memory.
 * A walk opens only for the A, the B or the Start, in an art other than
 * the game's; its nodes' spheres are taken through the matrix as the
 * game's own test takes them, the largest kept, the same turned or not,
 * and the pulse's size in it; it is placed on the title's screen through
 * the projection; and its mark goes into the push buffer, after making
 * space where it wouldn't fit. The Start's model is the save point's
 * bubble, its word and the ball: its first walk takes no node and finds
 * the ball, the smallest sphere, and the walks after take the ball alone,
 * the other nodes left to the game and noted for the log; its picture is
 * fitted to its ball, not grown; and the talking head's bubble is no
 * button. An upright size's mark goes the same way as a button's, and
 * reads back as its size. run.py checks the log's lines.
 */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "prompt_buttons.h"
#include "nv2a_prompts.h"

#define CHECK(c) do { if (!(c)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #c); exit(1); } } while (0)
#define CLOSE(a, b) (fabsf((float)(a) - (float)(b)) < 1e-3f * (1.0f + fabsf((float)(b))))

#define TOP     (4u << 20)   /* past the matrix stack's pointer, 0x264C04 */
#define MODELS  0x20000u     /* the display set's table of models, by id */
#define MODEL_A 0x30000u
#define MODEL_B 0x31000u
#define OTHER   0x32000u     /* a model of the set that is neither */
#define MODEL_BANDS 0x33000u   /* the set's 0x6B: the menus' bands, no button */
#define MODEL_START 0x34000u   /* the set's 0xFE: the save point's bubble with the Start's ball */
#define MODEL_TALK  0x35000u   /* the set's 0x7B: the talking head's bubble, no button */
#define NODE_BUBBLE 3u         /* the Start's nodes: the bubble, */
#define NODE_WORD   4u         /* its word, */
#define NODE_BALL   5u         /* and the ball */
#define START_NODES 3u
#define SIZE_OWN    0.9f       /* an upright size of a screen's own */
#define ESP     0x40000u     /* the guest's stack, as a node function finds it */
#define STACK   0x50000u     /* the stack's top entry */
#define MATRIX  0x51000u
#define NODES   0x60000u     /* three nodes, 0x6C apart */
#define NODE_SIZE 0x6Cu
#define DEVICE  0x70000u     /* D3D's device: its put and limit */
#define PUSH    0x80000u     /* its push buffer */
#define PUSH2   0x90000u     /* where make_space moves it */

static uint8_t *mem;
static int spaces;
static uint32_t space_gives;

static void put32(uint32_t va, uint32_t v) { memcpy(mem + va, &v, sizeof v); }
static uint32_t get32(uint32_t va) { uint32_t v; memcpy(&v, mem + va, sizeof v); return v; }
static void putf(uint32_t va, float f) { memcpy(mem + va, &f, sizeof f); }
static float bitsf(uint32_t u) { float f; memcpy(&f, &u, sizeof f); return f; }

static uint32_t make_space(void)
{
    spaces++;
    if (space_gives) {
        put32(DEVICE + WIDE_HUD_D3D_PUT, space_gives);
        put32(DEVICE + WIDE_HUD_D3D_LIMIT, space_gives + 0x100u);
    }
    return space_gives;
}

/* The matrix on top: turned by a about z, sized s, moved to (tx, ty, tz);
 * rows, D3D's way. */
static void matrix(float a, float s, float tx, float ty, float tz)
{
    const float c = cosf(a) * s, n = sinf(a) * s;
    const float m[16] = { c, n, 0, 0, -n, c, 0, 0, 0, 0, s, 0, tx, ty, tz, 1 };
    memcpy(mem + MATRIX, m, sizeof m);
}

/* Node i: its sphere's middle mid, its move and its radius. */
static void node(uint32_t i, float mx, float my, float mz, float vx, float vy, float vz, float r)
{
    const uint32_t n = NODES + i * NODE_SIZE;
    putf(n + PROMPT_BUTTONS_NODE_MID, mx);
    putf(n + PROMPT_BUTTONS_NODE_MID + 4u, my);
    putf(n + PROMPT_BUTTONS_NODE_MID + 8u, mz);
    putf(n + PROMPT_BUTTONS_NODE_MOVE, vx);
    putf(n + PROMPT_BUTTONS_NODE_MOVE + 4u, vy);
    putf(n + PROMPT_BUTTONS_NODE_MOVE + 8u, vz);
    putf(n + PROMPT_BUTTONS_NODE_R, r);
}

static void make(void)
{
    memset(mem, 0, TOP);
    put32(MODELS + PROMPT_BUTTONS_A * 4u, MODEL_A);
    put32(MODELS + PROMPT_BUTTONS_B * 4u, MODEL_B);
    put32(MODELS + 0x68u * 4u, OTHER);
    put32(MODELS + 0x6Bu * 4u, MODEL_BANDS);
    put32(MODELS + PROMPT_BUTTONS_START * 4u, MODEL_START);
    put32(MODELS + 0x7Bu * 4u, MODEL_TALK);
    put32(MATRIX_STACK, STACK);
    put32(STACK, MATRIX);
    /* A rim, the coin (the largest, its middle off the node's origin and
     * moved), and the letter. */
    node(0, 0, 0, 0, 0, 0, 0, 3.0f);
    node(1, 1.0f, 2.0f, 0, 0, 0, 0.5f, 10.0f);
    node(2, 0, 0, 0, 0, 0, 0, 6.0f);
    /* The save point's bubble, its word, and the Start's ball under it. */
    node(NODE_BUBBLE, 0, 0, 0, 0, 0, 0, 30.0f);
    node(NODE_WORD, 0, 5.0f, 0, 0, 0, 0, 14.0f);
    node(NODE_BALL, 0, -6.0f, 0, 0, 0, 0, 8.0f);
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
    put32(DEVICE + WIDE_HUD_D3D_LIMIT, PUSH + 0x100u);
}

/* The three nodes walked under the matrix on top. */
static void walk(PromptButtonsWalk *w)
{
    uint32_t i;
    for (i = 0; i < 3; i++) prompt_buttons_node(w, mem, TOP, NODES + i * NODE_SIZE);
}

/* The models' draw of n nodes from the first-th on, as
 * port/overrides/menus.c's model_node hands them to an open walk: a node
 * that is the button's taken and its `ret` done, any other counted and
 * left to the game. Returns the nodes the game drew, a bit each. */
static unsigned draw_nodes(PromptButtonsWalk *w, uint32_t first, uint32_t n)
{
    unsigned drawn = 0;
    uint32_t i;
    for (i = 0; i < n; i++) {
        const uint32_t at = NODES + (first + i) * NODE_SIZE;
        put32(ESP, 0x000476B5u);
        put32(ESP + 4u, MODEL_START);
        put32(ESP + 8u, at);
        if (prompt_buttons_takes(w)) {
            CHECK(prompt_buttons_node_ret(w, mem, TOP, ESP) == ESP + 4u);
        } else {
            prompt_buttons_pass(w, mem, TOP, at);
            drawn |= 1u << i;
        }
    }
    return drawn;
}

/* The save point's Start: its bubble's model, of which only the ball is
 * the button. */
static void case_start(void)
{
    static const uint32_t view[4] = { 0, 0, 640, 480 };
    PromptButtonsWalk w;
    float x, y, half;
    int what, box, art, t;
    uint32_t put;
    make();
    prompt_buttons_forget();
    CHECK(PROMPT_BUTTONS_START == 0xFEu);
    CHECK(prompt_buttons_id(PROMPT_BUTTONS_START) == 2 && prompt_buttons_start_node() == PROMPT_BUTTONS_LEARN);
    /* The talking head's bubble (test build editor1 took it for the
     * Start's) is no button: never begun, nor opened by its id. */
    CHECK(prompt_buttons_id(0x7Bu) == -1);
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_TALK, PROMPT_ART_XBOX, 0) && w.button == -1);
    CHECK(!prompt_buttons_open(&w, MODEL_TALK, 0x7Bu, PROMPT_ART_XBOX, 0) && w.button == -1);
    CHECK(prompt_buttons_control(0) == INPUT_CTL_A && prompt_buttons_control(1) == INPUT_CTL_B
          && prompt_buttons_control(2) == INPUT_CTL_START);
    CHECK(prompt_buttons_control(-1) == INPUT_CTL_A && prompt_buttons_control(PROMPT_BUTTONS_KINDS) == INPUT_CTL_A);
    /* The game's own art: never opened, and nothing found. */
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_GAME, 0) && w.button == -1);
    CHECK(!prompt_buttons_takes(&w));

    /* The first walk: no node taken, all three drawn by the game, even at
     * no size as the bubble opens; no mark; the ball found, the smallest. */
    matrix(0.0f, 0.0f, 40.0f, 60.0f, 800.0f);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_PLAYSTATION, 0));
    CHECK(w.button == 2 && w.only == PROMPT_BUTTONS_LEARN && w.id == PROMPT_BUTTONS_START);
    CHECK(draw_nodes(&w, NODE_BUBBLE, START_NODES) == 7u && w.nodes == START_NODES);
    CHECK(CLOSE(w.own[0], 30.0f) && CLOSE(w.own[1], 14.0f) && CLOSE(w.own[2], 8.0f));
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
    CHECK(prompt_buttons_end(&w, mem, DEVICE, 800.0f, 1.0f, view, make_space) == 0 && w.button == -1);
    CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH && prompt_buttons_start_node() == 2);

    /* From then on: the bubble's and the word's nodes the game's, each
     * noted with its sphere through the matrix for the log; the ball's
     * taken, and the mark the Start's, where the ball is, with the
     * animation's pulse in its size: PROMPT_BUTTONS_START_SIDE of the
     * ball's sphere, not a button's quarter more. */
    matrix(0.4f, 1.5f, 40.0f, 60.0f, 800.0f);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_PLAYSTATION, 0));
    CHECK(w.only == 2);
    CHECK(draw_nodes(&w, NODE_BUBBLE, START_NODES) == 3u && w.nodes == START_NODES && w.node == 2);
    CHECK(CLOSE(w.r, 12.0f) && CLOSE(w.scale, 1.5f) && CLOSE(w.mid[2], 800.0f));
    CHECK(CLOSE(w.mid[0], 40.0f + 9.0f * sinf(0.4f)) && CLOSE(w.mid[1], 60.0f - 9.0f * cosf(0.4f)));
    CHECK(CLOSE(w.told[0][0], 40.0f) && CLOSE(w.told[0][1], 60.0f) && CLOSE(w.told[0][2], 800.0f)
          && CLOSE(w.told[0][3], 45.0f));
    CHECK(CLOSE(w.told[1][0], 40.0f - 7.5f * sinf(0.4f)) && CLOSE(w.told[1][1], 60.0f + 7.5f * cosf(0.4f))
          && CLOSE(w.told[1][3], 21.0f));
    CHECK(CLOSE(w.told[2][0], w.mid[0]) && CLOSE(w.told[2][1], w.mid[1]) && CLOSE(w.told[2][3], 12.0f));
    CHECK(prompt_buttons_place(&w, 800.0f, 1.0f, view, &x, &y, &half));
    CHECK(PROMPT_BUTTONS_START_SIDE > 0.0f && PROMPT_BUTTONS_START_SIDE < 1.0f);
    CHECK(CLOSE(half, 12.0f * PROMPT_BUTTONS_START_SIDE));
    put = prompt_buttons_end(&w, mem, DEVICE, 800.0f, 1.0f, view, make_space);
    CHECK(put == PUSH && w.button == -1);
    CHECK(nv2a_prompts_mark_read(get32(PUSH + 4u), &what, &box, &art));
    CHECK(what == INPUT_CTL_START && !box && art == PROMPT_ART_PLAYSTATION);
    CHECK(CLOSE(bitsf(get32(PUSH + 8u)), x) && CLOSE(bitsf(get32(PUSH + 12u)), y)
          && CLOSE(bitsf(get32(PUSH + 16u)), half));
    /* The ball at no size (the bubble opening or closing): taken, and no
     * mark; the bubble and the word still the game's. */
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
    matrix(0.0f, 0.0f, 40.0f, 60.0f, 800.0f);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_KEYS, 0));
    CHECK(draw_nodes(&w, NODE_BUBBLE, START_NODES) == 3u);
    CHECK(prompt_buttons_end(&w, mem, DEVICE, 800.0f, 1.0f, view, make_space) == 0);
    CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH);
    /* Its flat draws go on, pulsing between 1.4 and 1.6 of its size: the
     * log gives the PROMPT_BUTTONS_START_AGAIN-th again, with its sphere's
     * least and most over the later half of them (run.py), and no draw
     * after it. */
    for (t = 2; t <= (int)PROMPT_BUTTONS_START_AGAIN + 4; t++) {
        put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
        matrix(0.0f, t <= (int)PROMPT_BUTTONS_START_AGAIN / 2 ? 0.5f : t % 2 ? 1.4f : 1.6f, 40.0f, 60.0f, 800.0f);
        CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_PLAYSTATION, 0));
        CHECK(draw_nodes(&w, NODE_BUBBLE, START_NODES) == 3u);
        CHECK(prompt_buttons_end(&w, mem, DEVICE, 800.0f, 1.0f, view, make_space) == PUSH);
    }
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
    /* The A's and the B's are all button: every node taken. */
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_A, PROMPT_ART_XBOX, 0) && w.only == PROMPT_BUTTONS_ALL);
    CHECK(draw_nodes(&w, 0, 3) == 0u && w.nodes == 3);
    w.button = -1;

    /* A model of one node is all ball. */
    prompt_buttons_forget();
    CHECK(prompt_buttons_start_node() == PROMPT_BUTTONS_LEARN);
    CHECK(prompt_buttons_open(&w, MODEL_START, PROMPT_BUTTONS_START, PROMPT_ART_XBOX, 0));
    CHECK(draw_nodes(&w, NODE_BALL, 1) == 1u);
    CHECK(prompt_buttons_end(&w, mem, DEVICE, 800.0f, 1.0f, view, make_space) == 0);
    CHECK(prompt_buttons_start_node() == PROMPT_BUTTONS_ALL);
    CHECK(prompt_buttons_open(&w, MODEL_START, PROMPT_BUTTONS_START, PROMPT_ART_XBOX, 0)
          && w.only == PROMPT_BUTTONS_ALL);
    w.button = -1;

    /* A model with no node to find it in: walked PROMPT_BUTTONS_TRIES
     * times, then left as the game draws it, said once. */
    prompt_buttons_forget();
    for (t = 0; t < PROMPT_BUTTONS_TRIES; t++) {
        CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_XBOX, 0));
        CHECK(prompt_buttons_end(&w, mem, DEVICE, 800.0f, 1.0f, view, make_space) == 0);
    }
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_START, PROMPT_ART_XBOX, 0) && w.button == -1);
    CHECK(prompt_buttons_start_node() == PROMPT_BUTTONS_LEARN);
    /* The A is opened as ever. */
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_A, PROMPT_ART_XBOX, 0));
    w.button = -1;
    prompt_buttons_forget();
    printf("prompt_buttons start: pass\n");
}

int main(void)
{
    static const uint32_t view[4] = { 0, 0, 640, 480 };
    PromptButtonsWalk w, turned, by_ret;
    float x, y, half;
    int button, box, art;
    uint32_t put, i;
    mem = (uint8_t *)calloc(TOP, 1);
    CHECK(mem != NULL);
    make();

    /* Opened only for the A or the B, in an art other than the game's. */
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_A, PROMPT_ART_PLAYSTATION, 1));
    CHECK(w.button == 0 && w.box == 1 && w.art == PROMPT_ART_PLAYSTATION && w.nodes == 0);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_B, PROMPT_ART_KEYS, 0));
    CHECK(w.button == 1 && w.box == 0 && w.art == PROMPT_ART_KEYS);
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_A, PROMPT_ART_GAME, 1) && w.button == -1);
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, OTHER, PROMPT_ART_NINTENDO, 1) && w.button == -1);
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, 0, PROMPT_ART_NINTENDO, 1));
    CHECK(!prompt_buttons_begin(&w, mem, TOP, 0, MODEL_A, PROMPT_ART_NINTENDO, 1));
    CHECK(!prompt_buttons_begin(&w, mem, TOP, TOP - 8u, MODEL_A, PROMPT_ART_NINTENDO, 1));
    /* The set's 0x6B is the menus' bands, no button (prompts7 drew it as a
     * B across the whole menu): never begun. The A and the B by their ids
     * from any set (the getter's note, port/overrides/menus.c). */
    CHECK(!prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_BANDS, PROMPT_ART_XBOX, 0) && w.button == -1);
    CHECK(prompt_buttons_open(&w, OTHER, PROMPT_BUTTONS_A, PROMPT_ART_NINTENDO, 0));
    CHECK(w.button == 0 && w.model == OTHER && w.id == PROMPT_BUTTONS_A && w.nodes == 0);
    CHECK(prompt_buttons_open(&w, OTHER, PROMPT_BUTTONS_B, PROMPT_ART_KEYS, 1) && w.button == 1 && w.box == 1);
    CHECK(!prompt_buttons_open(&w, OTHER, PROMPT_BUTTONS_B, PROMPT_ART_GAME, 0) && w.button == -1);
    CHECK(!prompt_buttons_open(&w, MODEL_BANDS, 0x6Bu, PROMPT_ART_NINTENDO, 0) && w.button == -1);
    CHECK(!prompt_buttons_open(&w, 0, PROMPT_BUTTONS_A, PROMPT_ART_NINTENDO, 0) && w.button == -1);
    CHECK(prompt_buttons_id(PROMPT_BUTTONS_A) == 0 && prompt_buttons_id(PROMPT_BUTTONS_B) == 1
          && prompt_buttons_id(0x6Bu) == -1 && prompt_buttons_id(0x68u) == -1 && prompt_buttons_id(0x11u) == -1);
    /* A closed walk takes no node. */
    walk(&w);
    CHECK(w.button == -1 && w.nodes == 0);

    /* The largest sphere, through the matrix: unturned at size 1, the
     * coin's middle (1, 2, 0.5) moved to (10, -5, 1000). */
    matrix(0.0f, 1.0f, 10.0f, -5.0f, 1000.0f);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_A, PROMPT_ART_NINTENDO, 1));
    walk(&w);
    CHECK(w.nodes == 3 && w.node == 1);
    CHECK(CLOSE(w.r, 10.0f) && CLOSE(w.scale, 1.0f));
    CHECK(CLOSE(w.mid[0], 11.0f) && CLOSE(w.mid[1], -3.0f) && CLOSE(w.mid[2], 1000.5f));

    /* A node function stood in for: its node taken from esp + 8 (its
     * return address at esp, the first argument at esp + 4), and esp + 4
     * given back, as its own `ret` would leave it. Without that the guest
     * stack slips 4 bytes for each node skipped, and the game crashes
     * after the walk. Closed, or with esp + 8 out of guest memory, no node
     * is taken, and the ret is the same. */
    CHECK(prompt_buttons_begin(&by_ret, mem, TOP, MODELS, MODEL_A, PROMPT_ART_NINTENDO, 1));
    for (i = 0; i < 3; i++) {
        put32(ESP, 0x000476B5u);
        put32(ESP + 4u, NODES + 2u * NODE_SIZE);
        put32(ESP + 8u, NODES + i * NODE_SIZE);
        CHECK(prompt_buttons_node_ret(&by_ret, mem, TOP, ESP) == ESP + 4u);
    }
    CHECK(by_ret.nodes == 3 && by_ret.node == 1 && CLOSE(by_ret.r, 10.0f));
    CHECK(CLOSE(by_ret.mid[0], 11.0f) && CLOSE(by_ret.mid[1], -3.0f) && CLOSE(by_ret.mid[2], 1000.5f));
    CHECK(prompt_buttons_node_ret(&by_ret, mem, TOP, TOP - 8u) == TOP - 4u && by_ret.nodes == 3);
    put32(0x10000u, NODES);
    CHECK(prompt_buttons_node_ret(&by_ret, mem, TOP, 0xFFF8u) == 0xFFFCu && by_ret.nodes == 3);
    put32(TOP - 4u, NODES);
    CHECK(prompt_buttons_node_ret(&by_ret, mem, TOP - 1u, TOP - 12u) == TOP - 8u && by_ret.nodes == 3);
    by_ret.button = -1;
    CHECK(prompt_buttons_node_ret(&by_ret, mem, TOP, ESP) == ESP + 4u && by_ret.nodes == 3);

    /* Turned, it is the same size, and its middle is where the turn puts
     * it: no turn is kept, only the place. Sized by the pulse, its radius
     * with it. */
    matrix(0.7f, 1.0f, 10.0f, -5.0f, 1000.0f);
    CHECK(prompt_buttons_begin(&turned, mem, TOP, MODELS, MODEL_A, PROMPT_ART_NINTENDO, 1));
    walk(&turned);
    CHECK(turned.node == 1 && CLOSE(turned.r, 10.0f) && CLOSE(turned.scale, 1.0f));
    CHECK(CLOSE(turned.mid[0], 10.0f + cosf(0.7f) - 2.0f * sinf(0.7f)));
    CHECK(CLOSE(turned.mid[1], -5.0f + sinf(0.7f) + 2.0f * cosf(0.7f)));
    matrix(0.7f, 1.25f, 10.0f, -5.0f, 1000.0f);
    CHECK(prompt_buttons_begin(&turned, mem, TOP, MODELS, MODEL_A, PROMPT_ART_NINTENDO, 1));
    walk(&turned);
    CHECK(CLOSE(turned.r, 12.5f) && CLOSE(turned.scale, 1.25f));
    turned.button = -1;

    /* On the screen: from the viewport's middle, focal pixels at a depth of
     * 1; the height's share of it down; the picture a quarter wider than the
     * sphere (10 at that depth), then 12.5% larger (NV2A_PROMPT_LARGER). */
    CHECK(prompt_buttons_place(&w, 1000.5f, 1.0f, view, &x, &y, &half));
    CHECK(CLOSE(x, 331.0f) && CLOSE(y, 243.0f) && CLOSE(half, 12.5f * 1.125f));
    CHECK(prompt_buttons_place(&w, 1000.5f, 2.0f, view, &x, &y, &half));
    CHECK(CLOSE(y, 246.0f) && CLOSE(half, 12.5f * 1.125f));
    {
        static const uint32_t part[4] = { 100, 50, 200, 100 };
        CHECK(prompt_buttons_place(&w, 1000.5f, 1.0f, part, &x, &y, &half));
        CHECK(CLOSE(x, 211.0f) && CLOSE(y, 103.0f));
    }
    CHECK(!prompt_buttons_place(&w, 0.0f, 1.0f, view, &x, &y, &half));

    /* The mark, at the put pointer, and the pointer past it. */
    put = prompt_buttons_end(&w, mem, DEVICE, 1000.5f, 1.0f, view, make_space);
    CHECK(put == PUSH && spaces == 0 && w.button == -1);
    CHECK(get32(PUSH) == ((NV2A_PROMPT_MARK_WORDS << 18) | NV2A_PROMPT_MARK_METHOD));
    CHECK(nv2a_prompts_mark_read(get32(PUSH + 4u), &button, &box, &art));
    CHECK(button == INPUT_CTL_A && box == 1 && art == PROMPT_ART_NINTENDO);
    CHECK(CLOSE(bitsf(get32(PUSH + 8u)), 331.0f) && CLOSE(bitsf(get32(PUSH + 12u)), 243.0f)
          && CLOSE(bitsf(get32(PUSH + 16u)), 12.5f * 1.125f));
    CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH + 20u);
    /* Anything else isn't read as one: another tag, a control or a group
     * there isn't, an art there isn't. Every control and every group is. */
    CHECK(!nv2a_prompts_mark_read(0x48550000u, &button, &box, &art));
    CHECK(!nv2a_prompts_mark_read(NV2A_PROMPT_MARK_TAG | (uint32_t)INPUT_CTLS, &button, &box, &art));
    CHECK(!nv2a_prompts_mark_read(NV2A_PROMPT_MARK_TAG | (uint32_t)(NV2A_PROMPT_MARK_GROUP - 1), &button, &box,
                                  &art));
    CHECK(!nv2a_prompts_mark_read(NV2A_PROMPT_MARK_TAG | (uint32_t)(NV2A_PROMPT_MARK_GROUP + PROMPT_GROUPS),
                                  &button, &box, &art));
    CHECK(!nv2a_prompts_mark_read(nv2a_prompts_mark(INPUT_CTL_A, 0, PROMPT_ARTS), &button, &box, &art));
    CHECK(nv2a_prompts_mark_read(NV2A_PROMPT_MARK_TAG | 0x200u, &button, &box, &art));   /* a fade */
    {
        int c, a;
        for (a = 0; a < PROMPT_ARTS; a++) {
            for (c = 0; c < INPUT_CTLS; c++)
                CHECK(nv2a_prompts_mark_read(nv2a_prompts_mark(c, a & 1, a), &button, &box, &art)
                      && button == c && box == (a & 1) && art == a);
            for (c = 0; c < PROMPT_GROUPS; c++)
                CHECK(nv2a_prompts_mark_read(nv2a_prompts_mark(NV2A_PROMPT_MARK_GROUP + c, 0, a), &button, &box,
                                             &art)
                      && button == NV2A_PROMPT_MARK_GROUP + c && !box && art == a);
        }
    }

    /* An upright size's mark: read as its size, and not as a flat
     * button's or a window's; a flat button's, a size of 0, none, past the
     * most, or a stray word, not read as one; none with no device. */
    {
        uint32_t words[NV2A_PROMPT_MARK_WORDS];
        float grow = 0.0f;
        unsigned k;
        put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
        CHECK(prompt_buttons_upright(mem, DEVICE, SIZE_OWN, make_space) == PUSH);
        CHECK(get32(PUSH) == ((NV2A_PROMPT_MARK_WORDS << 18) | NV2A_PROMPT_MARK_METHOD) && spaces == 0);
        CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH + 20u);
        for (k = 0; k < NV2A_PROMPT_MARK_WORDS; k++) words[k] = get32(PUSH + 4u + 4u * k);
        CHECK(nv2a_prompts_upright_read(words, &grow) && CLOSE(grow, SIZE_OWN));
        CHECK(!nv2a_prompts_mark_read(words[0], &button, &box, &art));
        {
            float left, right;
            CHECK(!nv2a_prompts_window_read(words, &left, &right));
        }
        words[1] = 0x7FC00000u;                 /* no number */
        CHECK(!nv2a_prompts_upright_read(words, &grow));
        words[1] = 0u;
        CHECK(!nv2a_prompts_upright_read(words, &grow));
        memcpy(&words[1], &(float){ NV2A_PROMPT_UPRIGHT_MOST * 2.0f }, sizeof words[1]);
        CHECK(!nv2a_prompts_upright_read(words, &grow));
        memcpy(&words[1], &(float){ NV2A_PROMPT_UPRIGHT_GROW }, sizeof words[1]);
        CHECK(nv2a_prompts_upright_read(words, &grow) && grow == NV2A_PROMPT_UPRIGHT_GROW);
        words[3] = 1u;
        CHECK(!nv2a_prompts_upright_read(words, &grow));
        words[3] = 0u;
        words[0] = nv2a_prompts_mark(0, 1, PROMPT_ART_XBOX);
        CHECK(!nv2a_prompts_upright_read(words, &grow));
        CHECK(prompt_buttons_upright(mem, 0, SIZE_OWN, make_space) == 0);
    }

    /* A window's mark (the graffiti editor's ticker's, for its pictures),
     * pushed as a button's is: read as its ends, a window while its right
     * is above its left and none after; not as a button's or a size's; and
     * no number, or a stray last word, not read as one. */
    {
        uint32_t words[NV2A_PROMPT_MARK_WORDS] = { NV2A_PROMPT_WINDOW_TAG, 0u, 0u, 0u };
        float left = -1.0f, right = -1.0f, grow;
        unsigned k;
        memcpy(&words[1], &(float){ 80.0f }, sizeof words[1]);
        memcpy(&words[2], &(float){ 560.0f }, sizeof words[2]);
        put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
        CHECK(prompt_buttons_push(mem, DEVICE, words, make_space) == PUSH && spaces == 0);
        for (k = 0; k < NV2A_PROMPT_MARK_WORDS; k++) CHECK(get32(PUSH + 4u + 4u * k) == words[k]);
        CHECK(nv2a_prompts_window_read(words, &left, &right) && left == 80.0f && right == 560.0f);
        CHECK(!nv2a_prompts_mark_read(words[0], &button, &box, &art));
        CHECK(!nv2a_prompts_upright_read(words, &grow));
        words[1] = words[2] = 0u;                /* none */
        CHECK(nv2a_prompts_window_read(words, &left, &right) && !(right > left));
        words[2] = 0x7FC00000u;                  /* no number */
        CHECK(!nv2a_prompts_window_read(words, &left, &right));
        words[2] = 0u;
        words[3] = 1u;
        CHECK(!nv2a_prompts_window_read(words, &left, &right));
        words[3] = 0u;
        words[0] = nv2a_prompts_mark(INPUT_CTL_A, 0, PROMPT_ART_XBOX);
        CHECK(!nv2a_prompts_window_read(words, &left, &right));
    }

    /* A line's marks, open and shut (round a line of the game's text with
     * pictures, for its letters' depth): pushed as a button's is, read as
     * open or shut, and not as a button's, a size's or a window's; any
     * other word 1, or a stray last word, not read as one; none with no
     * device. */
    {
        uint32_t words[NV2A_PROMPT_MARK_WORDS];
        float left, right, grow;
        int open = -1, o;
        unsigned k;
        for (o = 1; o >= 0; o--) {
            put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
            CHECK(prompt_buttons_line(mem, DEVICE, o, make_space) == PUSH && spaces == 0);
            CHECK(get32(PUSH) == ((NV2A_PROMPT_MARK_WORDS << 18) | NV2A_PROMPT_MARK_METHOD));
            CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH + 20u);
            for (k = 0; k < NV2A_PROMPT_MARK_WORDS; k++) words[k] = get32(PUSH + 4u + 4u * k);
            CHECK(words[0] == NV2A_PROMPT_LINE_TAG
                  && words[1] == (o ? NV2A_PROMPT_LINE_OPEN : NV2A_PROMPT_LINE_SHUT));
            CHECK(nv2a_prompts_line_read(words, &open) && open == o);
            CHECK(!nv2a_prompts_mark_read(words[0], &button, &box, &art));
            CHECK(!nv2a_prompts_upright_read(words, &grow));
            CHECK(!nv2a_prompts_window_read(words, &left, &right));
        }
        words[1] = 2u;
        CHECK(!nv2a_prompts_line_read(words, &open));
        words[1] = NV2A_PROMPT_LINE_OPEN;
        words[3] = 1u;
        CHECK(!nv2a_prompts_line_read(words, &open));
        words[3] = 0u;
        words[0] = NV2A_PROMPT_WINDOW_TAG;
        CHECK(!nv2a_prompts_line_read(words, &open));
        CHECK(prompt_buttons_line(mem, 0, 1, make_space) == 0);
    }

    /* The B out of the box, near the limit: space made first. */
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH + 0x100u - 16u);
    space_gives = PUSH2;
    matrix(0.0f, 1.0f, -20.0f, 0.0f, 500.0f);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_B, PROMPT_ART_XBOX, 0));
    walk(&w);
    put = prompt_buttons_end(&w, mem, DEVICE, 500.0f, 1.0f, view, make_space);
    CHECK(put == PUSH2 && spaces == 1);
    CHECK(nv2a_prompts_mark_read(get32(PUSH2 + 4u), &button, &box, &art));
    CHECK(button == INPUT_CTL_B && box == 0 && art == PROMPT_ART_XBOX);
    CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH2 + 20u);

    /* No room after making space: no mark, said once. */
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH2 + 0x100u);
    space_gives = 0;
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_B, PROMPT_ART_XBOX, 0));
    walk(&w);
    CHECK(prompt_buttons_end(&w, mem, DEVICE, 500.0f, 1.0f, view, make_space) == 0 && spaces == 2);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_B, PROMPT_ART_XBOX, 0));
    walk(&w);
    CHECK(prompt_buttons_end(&w, mem, DEVICE, 500.0f, 1.0f, view, make_space) == 0 && spaces == 3);

    /* Behind the eye: not placed, nothing written, said once. */
    put32(DEVICE + WIDE_HUD_D3D_PUT, PUSH);
    matrix(0.0f, 1.0f, 0.0f, 0.0f, -100.0f);
    CHECK(prompt_buttons_begin(&w, mem, TOP, MODELS, MODEL_A, PROMPT_ART_KEYS, 0));
    walk(&w);
    CHECK(prompt_buttons_end(&w, mem, DEVICE, 500.0f, 1.0f, view, make_space) == 0);
    CHECK(get32(DEVICE + WIDE_HUD_D3D_PUT) == PUSH && w.button == -1);

    case_start();
    printf("prompt_buttons: all cases pass\n");
    free(mem);
    return 0;
}
