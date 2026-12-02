# NV2A -> OpenGL backend.
#
# Separate from nv2a_pb_raster (the software rasteriser): this one turns the same pushbuffer into real
# draw calls. Built only where EGL and GL are available; on a host without
# them the runtime keeps the software path and nothing else changes.
set(NV2A_GL_SOURCES
    nv2a_vsh.c
    nv2a_vsh_interp.c
    nv2a_psh.c
    nv2a_uniforms.c
    nv2a_gl.c
    nv2a_prof.c                 # where a frame's CPU time goes, and the card's own clock
    nv2a_settings.c             # the settings file: the renderer's keys in it
    nv2a_window.c               # the SDL window: keyboard, hotkeys, full screen, the menu's display rows
    nv2a_present.c              # the presenter thread, and the present at each flip
    nv2a_flip.c                 # the title's flip: the surface shown, and whether there is a frame
    nv2a_surface.c              # the surfaces: the render targets' cache, and the one a draw binds
    nv2a_program.c              # the programs built for a draw, and their constants
    nv2a_tex_decode.c           # the textures' formats, and their decode to RGBA
    nv2a_tex_cache.c            # the texture cache: the sampler, the upload, the upscaled copies
    nv2a_prompts_draw.c         # the button prompts drawn: their copies, flat and upright
    nv2a_widescreen.c           # widescreen's frame: the widened scene, the squeeze, the sides filled
    nv2a_vc.c                   # the vertex cache
    nv2a_vc_debug.c             # the vertex cache's debugging switches: those that turn it off
    nv2a_diag.c                 # the draw ring and log, the dumps, the per-draw notes, the GL error check
    nv2a_pace.c                 # the frame pacing
    nv2a_pace_lock.c            # the frame pacing in step with the display: the next frame's deadline
    nv2a_imm.c                  # immediate-mode vertices
    nv2a_draw.c                 # a draw, step by step: its indices to the draw call
    nv2a_draw_probes.c          # the draw's probes: the RECOMP_GL_ logs and views, and the lines every run prints
    nv2a_gfx_gl.c
    nv2a_shader_cache.c
    nv2a_smaa.c                 # SMAA's sources and look-up textures (smaa/)
    nv2a_scale.c                # the internal resolution, and where its frame goes
    nv2a_fit.c                  # the frame put in the window, halved first if need be
    nv2a_wide.c                 # widescreen's maths: the squeeze, the 2D overlays, their clip, the HUD's move
    nv2a_hud_scale.c            # HUD scale's maths: its steps, hudscale=, where a piece is drawn at its size
    nv2a_seethru.c              # the see-through fix: which draws are split, and the held-back list
    nv2a_upscale.c              # 2D, 3D and graffiti upscaling: which textures each takes, and the caps
    nv2a_upscale_glsl.c         # upscaling: Super-xBR's passes, for the device
    nv2a_latency.c              # the input latency log: presses to the frames that show them
    nv2a_prompts.c              # the button prompts: the game's icon textures, found and drawn over
)
if(CMAKE_SYSTEM_NAME STREQUAL "Linux")
    # The display's refreshes as the kernel counts them, for frame pacing
    # with an SDL window (and nothing without one).
    list(APPEND NV2A_GL_SOURCES nv2a_display_clock.c)
endif()

add_library(xbox_nv2a_gl STATIC ${NV2A_GL_SOURCES})

target_include_directories(xbox_nv2a_gl PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${CMAKE_CURRENT_SOURCE_DIR}/../d3d
)

#
# How the context is obtained.
#
# EGL with a surfaceless display is the headless default: no window server
# needed, which is what a build box wants. The game's Linux build gives the
# window and its context to SDL2 instead:
#
#   cmake -DNV2A_GL_CONTEXT=sdl ..
#
if(WIN32 AND NOT DEFINED NV2A_GL_CONTEXT)
    # Windows has no EGL: the window and its context are SDL2's.
    set(NV2A_GL_CONTEXT "sdl")
elseif(NOT DEFINED NV2A_GL_CONTEXT)
    set(NV2A_GL_CONTEXT "egl")
endif()

find_package(OpenGL REQUIRED)

if(NV2A_GL_CONTEXT STREQUAL "sdl")
    find_package(SDL2 REQUIRED)
    target_compile_definitions(xbox_nv2a_gl PUBLIC NV2A_GL_USE_SDL=1)
    target_include_directories(xbox_nv2a_gl PUBLIC ${SDL2_INCLUDE_DIRS})
    if(TARGET SDL2::SDL2)
        target_link_libraries(xbox_nv2a_gl PUBLIC OpenGL::GL SDL2::SDL2 m)
    else()
        target_link_libraries(xbox_nv2a_gl PUBLIC OpenGL::GL ${SDL2_LIBRARIES} m)
    endif()
    # The window hands each pad's buttons and triggers to the input layer
    # (src/input/input_remap.h, input_remap_pad_event), for the port's own
    # controls, as the free camera's switch.
else()
    target_link_libraries(xbox_nv2a_gl PUBLIC OpenGL::GL EGL m)
endif()
# The button prompts (nv2a_prompts.c) draw the input layer's pictures
# (src/input/prompt_art.h), with whichever context. src/input is added after
# this directory: the target is found when the build is generated.
target_link_libraries(xbox_nv2a_gl PRIVATE xbox_input)
if(WIN32)
    # opengl32.dll exports OpenGL 1.1 and nothing after it; the 3.3 core entry
    # points come through libepoxy, which asks the driver for them.
    find_path(EPOXY_INCLUDE_DIR epoxy/gl.h REQUIRED)
    find_library(EPOXY_LIBRARY epoxy REQUIRED)
    target_include_directories(xbox_nv2a_gl PUBLIC ${EPOXY_INCLUDE_DIR})
    target_link_libraries(xbox_nv2a_gl PUBLIC ${EPOXY_LIBRARY})
endif()
message(STATUS "nv2a_gl context: ${NV2A_GL_CONTEXT}")

target_compile_options(xbox_nv2a_gl PRIVATE -Wall -Wextra -O2)

# The in-game menu (F1, or Back on a controller), src/menu: drawn
# over this SDL window, so built only with it.
if(NV2A_GL_CONTEXT STREQUAL "sdl")
    set(_nv2a_gl_menu_default ON)
else()
    set(_nv2a_gl_menu_default OFF)
endif()
option(NV2A_GL_MENU "nv2a_gl: the in-game menu (Dear ImGui, src/menu)" ${_nv2a_gl_menu_default})
if(NV2A_GL_MENU)
    if(NOT NV2A_GL_CONTEXT STREQUAL "sdl")
        message(FATAL_ERROR "NV2A_GL_MENU needs NV2A_GL_CONTEXT=sdl")
    endif()
    # xbox_menu itself is added from the top level, after this directory.
    target_link_libraries(xbox_nv2a_gl PUBLIC xbox_menu)
    message(STATUS "nv2a_gl: in-game menu (Dear ImGui) on")
endif()
