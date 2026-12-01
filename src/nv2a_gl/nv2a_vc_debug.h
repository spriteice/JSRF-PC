/*
 * The vertex cache's debugging switches (nv2a_vc_debug.c). A debugging switch
 * that reads a draw's converted vertices back would read nothing with the
 * cache on, so setting one turns the cache off (vc_on): every RECOMP_GL_
 * switch does, but those on its list, which read nothing back.
 *
 * Plain C, with nothing of GL's or SDL's, so a test builds it
 * (tests/vc_debug).
 */
#ifndef NV2A_VC_DEBUG_H
#define NV2A_VC_DEBUG_H

#ifdef __cplusplus
extern "C" {
#endif

/* The first RECOMP_GL_ switch the environment has that isn't on the list,
 * by its name; NULL for none. */
const char *nv2a_vc_debug_switch(void);

#ifdef __cplusplus
}
#endif

#endif
