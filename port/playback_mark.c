/* The mark that a recording plays (playback_mark.h). */
#include "playback_mark.h"

#include <string.h>

#include "playback.h"

static float clamp01(double v)
{
    return v <= 0.0 ? 0.0f : v >= 1.0 ? 1.0f : (float)v;
}

static uint32_t with_alpha(uint32_t rgb, float a)
{
    return ((uint32_t)(a * 255.0f + 0.5f) << 24) | (rgb & 0x00FFFFFFu);
}

/* a to b, t of the way, each channel. */
static uint32_t mix(uint32_t a, uint32_t b, float t)
{
    uint32_t out = 0;
    int k;
    for (k = 0; k < 24; k += 8) {
        float ca = (float)((a >> k) & 0xFFu), cb = (float)((b >> k) & 0xFFu);
        out |= (uint32_t)(ca + (cb - ca) * t + 0.5f) << k;
    }
    return out;
}

static void begin(PbMark *m, int phase, double now)
{
    m->phase = phase;
    m->at = now;
}

void playback_mark_play(PbMark *m)
{
    m->phase = PB_MARK_DUE;
    m->at = 0.0;
    m->colour = PB_MARK_WHITE;
}

void playback_mark_end(PbMark *m, int how, double now)
{
    if (m->phase == PB_MARK_HIDDEN || m->phase == PB_MARK_ENDED || m->phase == PB_MARK_OUT) return;
    m->colour = how == PLAYBACK_MARK_FINISHED ? PB_MARK_GREEN
              : how == PLAYBACK_MARK_TAKEN ? PB_MARK_BLUE : PB_MARK_RED;
    begin(m, PB_MARK_ENDED, now);
}

int playback_mark_frame(PbMark *m, double now, PbMarkShape *s)
{
    double t, scale = 1.0;
    float tint = 0.0f;
    memset(s, 0, sizeof *s);
    if (m->phase == PB_MARK_DUE) begin(m, PB_MARK_IN, now);
    if (m->phase == PB_MARK_IN && now - m->at >= PB_MARK_IN_TIME) begin(m, PB_MARK_ON, m->at + PB_MARK_IN_TIME);
    if (m->phase == PB_MARK_ENDED && now - m->at >= PB_MARK_TINT_TIME + PB_MARK_HOLD)
        begin(m, PB_MARK_OUT, m->at + PB_MARK_TINT_TIME + PB_MARK_HOLD);
    if (m->phase == PB_MARK_OUT && now - m->at >= PB_MARK_OUT_TIME) m->phase = PB_MARK_HIDDEN;
    t = now - m->at;
    switch (m->phase) {
    case PB_MARK_IN:
        s->alpha = clamp01(t / PB_MARK_IN_TIME);
        scale = PB_MARK_IN_FROM + (1.0 - PB_MARK_IN_FROM) * s->alpha;
        break;
    case PB_MARK_ON:
        s->alpha = 1.0f;
        break;
    case PB_MARK_ENDED:
        s->alpha = 1.0f;
        tint = clamp01(t / PB_MARK_TINT_TIME);
        break;
    case PB_MARK_OUT:
        s->alpha = 1.0f - clamp01(t / PB_MARK_OUT_TIME);
        scale = 1.0 + (PB_MARK_OUT_TO - 1.0) * clamp01(t / PB_MARK_OUT_TIME);
        tint = 1.0f;
        break;
    default:
        return 0;
    }
    if (s->alpha <= 0.0f) return 0;
    s->cx = PB_MARK_LEFT + PB_MARK_SIZE * 0.5f;
    s->cy = PB_MARK_MIDDLE_Y;
    s->r = (float)(PB_MARK_SIZE * 0.5 * scale);
    s->disc = with_alpha(mix(PB_MARK_WHITE, m->colour, tint), s->alpha);
    return 1;
}
