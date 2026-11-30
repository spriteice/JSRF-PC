# MCPX APU Emulation Library
# Extracted from xemu (https://github.com/xemu-project/xemu)
#
# Voice Processor (VP): ADPCM/PCM decode, sample mixing, envelopes, filters
# Global Processor (GP): Stub - effects bypass
# Encode Processor (EP): Stub - direct mixbin passthrough

set(XBOX_APU_SOURCES
    apu_core.c
    apu_output.c                # the sound's output and the test tone
    apu_pacing.c                # the frame thread and its pacing
    apu_mixer.c                 # the software mixer
    apu_vp.c
    apu_dsp.c
    apu_channels.c
    apu_gpfx.c
    # SDL2's audio, answering the sound back end's entry points
    # (apu_xaudio2.h), on Linux and Windows, and the ring it pulls from.
    apu_sdl.c
    apu_ring.c
)

add_library(xbox_apu STATIC ${XBOX_APU_SOURCES})

target_include_directories(xbox_apu PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})

# The platform layer (on Linux, Win32 primitives on POSIX), SDL2's audio and
# libm.
find_package(SDL2 REQUIRED)
target_link_libraries(xbox_apu PRIVATE platform SDL2::SDL2 m)
if(WIN32)
    target_link_libraries(xbox_apu PRIVATE kernel32 winmm)
endif()

target_compile_options(xbox_apu PRIVATE -Wall -Wextra)
