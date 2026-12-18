/* Guest physical addresses name either ordinary RAM or the separate
 * contiguous window. Only the GPU also accepts untagged window offsets. */
#pragma once
#include <stdint.h>

#define XBOX_CONTIG_BASE 0x80000000u
#define XBOX_CONTIG_SIZE (64u * 1024u * 1024u)

enum xbox_phys_source {
    XBOX_PHYS_GUEST,    /* MmGetPhysicalAddress preserves the window tag */
    XBOX_PHYS_APU,      /* tagged, with a 26-bit offset on either bus */
    XBOX_PHYS_DMA       /* a GPU offset below the mark or over the image */
};

static inline uint32_t xbox_phys_resolve(enum xbox_phys_source source, uint32_t addr,
                                         uint32_t high_water, int force_window)
{
    if (source == XBOX_PHYS_APU)
        return (force_window ? XBOX_CONTIG_BASE : addr & XBOX_CONTIG_BASE)
             | (addr & (XBOX_CONTIG_SIZE - 1));
    if (source == XBOX_PHYS_DMA && addr < XBOX_CONTIG_SIZE &&
        (addr < high_water || force_window))
        return XBOX_CONTIG_BASE + addr;
    return addr;
}
