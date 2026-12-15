#ifndef NV2A_PROMPTS_DRAW_H
#define NV2A_PROMPTS_DRAW_H

#include "nv2a_prompts.h"
#include "nv2a_vc.h"

void prompts_shows(Nv2aPromptShows *s);
void prompts_take(void);
void prompts_copy(uint32_t k, int f);
void prompts_mark(void);
void prompts_upright_frame_end(void);
void prompts_line_depth(const VtxLive *live, int nlive, const int *attr_at, int slot);
void prompts_upright_draw(float *vbuf, uint32_t out_n, uint32_t stride, const int *attr_at, int mode, int slot);
int prompts_upright_wanted(void);
void prompts_mark_word(unsigned i, uint32_t word);
int prompts_line_open(void);

#if defined(NV2A_GL_USE_SDL)
void prompts_copies_start(void);
#endif

#endif /* NV2A_PROMPTS_DRAW_H */
