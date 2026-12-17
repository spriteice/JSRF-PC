/* What nv2a_device.c, the NV2A device's side of the memory layout, gives the
 * kernel's other units: its acknowledgement thread started and stopped, and
 * its trace switch. Its calls for the title's side (the kick, the register
 * queue, the mirrors) are in xbox_memory_layout.h. */

#ifndef XBOX_NV2A_DEVICE_H
#define XBOX_NV2A_DEVICE_H

#ifdef __cplusplus
extern "C" {
#endif

/* Offsets shared by the register model, MMIO counters and GPU worker. */
#define NV2A_USER_DMA_PUT  0x800040u
#define NV2A_USER_DMA_GET  0x800044u
#define NV2A_PCRTC_START   0x600800u
#define NV2A_CACHE1_STATUS 0x003214u
#define NV2A_RUNOUT_STATUS 0x002400u
#define NV2A_PFB_WBC       0x100410u
#define NV2A_PFB_WBC_FLUSH 0x00010000u

/* The worker takes the queued flush count for its report. In comparison
 * mode only, it completes pending flushes between walks. */
unsigned long nv2a_take_flushes(void);
void nv2a_queue_off_boundary(void);

/* The acknowledgement thread started, on the NV2A's register aperture
 * (xbox_GetNv2aMemory): 1, or 0 if it couldn't be. */
int xbox_Nv2aAckStart(void);
/* It stopped and waited for, up to a second (xbox_MemoryLayoutShutdown). */
void xbox_Nv2aAckStop(void);
/* RECOMP_NV2A_TRACE, RECOMP_PB_SCAN or the pushbuffer executor: the thread
 * walks the pushbuffer and logs what the device does. Set once, as the
 * aperture is mapped. */
void nv2a_device_set_trace(int on);

#ifdef __cplusplus
}
#endif

#endif /* XBOX_NV2A_DEVICE_H */
