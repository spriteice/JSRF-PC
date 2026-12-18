/* A playback indicator carried by the flat-picture method. Its centre is
 * in whole 640x480 pixels, its animated radius in floating-point pixels.
 * Only the renderer owns the picture. No pointers cross the queue. */
#ifndef NV2A_PLAYBACK_H
#define NV2A_PLAYBACK_H

#include <stdint.h>
#include <string.h>

#define NV2A_PLAYBACK_TAG  0x50520000u  /* "PR" */
#define NV2A_PLAYBACK_SIGN 0x001B1E26u

static inline void nv2a_playback_mark(uint32_t words[4], unsigned x, unsigned y, float radius, uint32_t disc)
{
    words[0] = NV2A_PLAYBACK_TAG;
    words[1] = x | (y << 16);
    memcpy(words + 2, &radius, sizeof radius);
    words[3] = disc;
}

static inline int nv2a_playback_read(const uint32_t words[4], float *x, float *y, float *radius, uint32_t *disc)
{
    if (words[0] != NV2A_PLAYBACK_TAG) return 0;
    *x = (float)(words[1] & 0xFFFFu);
    *y = (float)(words[1] >> 16);
    memcpy(radius, words + 2, sizeof *radius);
    *disc = words[3];
    return *x <= 640 && *y <= 480 && *radius > 0 && *radius <= 240;
}

/* Straight-alpha RGBA. The disc tint is baked into the picture and the
 * fade is applied to the whole picture at draw time. Sample four points
 * per pixel along the circular edge and the play sign. */
static inline void nv2a_playback_picture(uint8_t *rgba, int px, uint32_t disc)
{
    int x, y, i, k;
    for (y = 0; y < px; y++) {
        for (x = 0; x < px; x++, rgba += 4) {
            unsigned inside = 0, sign = 0;
            for (i = 0; i < 4; i++) {
                float u = (2.0f * (float)x + 0.5f + (float)(i & 1)) / (float)px - 1.0f;
                float v = (2.0f * (float)y + 0.5f + (float)(i >> 1)) / (float)px - 1.0f;
                inside += u * u + v * v <= 1.0f;
                sign += u >= -0.225f && (v < 0 ? -v : v) * 0.675f <= (0.45f - u) * 0.425f;
            }
            for (k = 0; k < 3; k++) {
                unsigned shift = 16u - 8u * (unsigned)k;
                unsigned a = (disc >> shift) & 255u, b = (NV2A_PLAYBACK_SIGN >> shift) & 255u;
                rgba[k] = (uint8_t)((a * (4u - sign) + b * sign + 2u) / 4u);
            }
            rgba[3] = (uint8_t)((inside * 255u + 2u) / 4u);
        }
    }
}
#endif
