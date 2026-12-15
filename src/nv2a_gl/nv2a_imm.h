#ifndef NV2A_IMM_H
#define NV2A_IMM_H

#include <stdint.h>

int attr_method(uint32_t m);
int imm_method(uint32_t method, uint32_t param);
void imm_draw(void);
void imm_begin(void);
void imm_end(void);
int imm_pending(void);
int imm_drawing(void);

#endif /* NV2A_IMM_H */
