#ifndef NV2A_GL_PLATFORM_H
#define NV2A_GL_PLATFORM_H

/* Context, platform headers and runtime hooks for the renderer. */

#include <stdint.h>
#include "platform/switches.h"
#include "platform/host_info.h"

/*
 * Two ways to get a 3.3 core context.
 *
 * EGL with a surfaceless display is what a headless Linux box wants: no
 * window server, no window, just a context to render into an FBO. The
 * renderer's tests use it.
 *
 * SDL2 gives a window and a context, on Linux and on Windows (which has no
 * EGL): it is what the game's builds use.
 */
#define GL_GLEXT_PROTOTYPES 1
#if defined(NV2A_GL_USE_SDL)
#  include <SDL2/SDL.h>
#  include <sys/stat.h>
#  include "input_prompts.h"     /* the button prompts' style and icons, src/input */
#  include "input_remap.h"
#  if defined(XBOXRECOMP_MENU)
#    include "menu_sdl.h"        /* the in-game menu (F1), src/menu */
#    include "menu.h"
#  endif
#  if defined(_WIN32)
     /* opengl32.dll stops at OpenGL 1.1: everything after it is fetched from
      * the driver at run time, which libepoxy does behind the usual names. */
#    include <epoxy/gl.h>
#    include <direct.h>
#  else
#    include <GL/gl.h>
#    include <GL/glext.h>
#  endif
#else
#  include <EGL/egl.h>
#  include <EGL/eglext.h>
#  include <GL/gl.h>
#  include <GL/glext.h>
#endif

#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <math.h>
#include <time.h>
#include <stddef.h>

#include "d3d8_swizzle.h"          /* swizzle + DXT helpers, header-only */
#include "platform/recomp_log.h"

#if defined(_WIN32)
/* Windows' mkdir takes no mode. */
#  define mkdir(path, mode) _mkdir(path)
#endif

/* Weak lock hooks allow standalone capture without a guest. */
extern int xbox_guest_lock_drop(void) __attribute__((weak));
extern unsigned long g_vblank_count __attribute__((weak));
extern void xbox_guest_lock_retake(int) __attribute__((weak));
extern ptrdiff_t xbox_GetMemoryOffset(void);
extern uint32_t xbox_ContiguousAllocatedBytes(void);
extern uint32_t xbox_ContiguousBlockSerial(uint32_t va);

#if defined(NV2A_GL_USE_SDL)
uint32_t xbox_Nv2aDmaPut(void);
extern void recomp_restart_self(void) __attribute__((weak));
#endif

extern void playback_flip(int (*shot)(const char *path)) __attribute__((weak));

#endif /* NV2A_GL_PLATFORM_H */
