cmake_minimum_required(VERSION 3.20)

# JSRF-PC -- the game, built from this repository.
#
# The generated code is not in the repository (it is derived from the game's
# executable): produce it from your own default.xbe with the pipeline in
# tools/recomp, into port/recomp/gen (the folder .gitignore keeps out of git),
# or point JSRF_GEN_DIR at a folder named recomp/gen elsewhere. Then:
#
#   cmake -S port -B build -DCMAKE_BUILD_TYPE=Release
#   cmake --build build
#
# On Linux add -DNV2A_GL_CONTEXT=sdl (a window, sound and pads through SDL2).
#
# The version is the release tag this tree is at (git describe: "b1", or
# "b1-3-gabc1234-dirty" between releases); a tree without its git history
# (an export) passes it with -DJSRF_VERSION=. The engine prints it on its
# first line and answers --version; the launchers take it from there.
# This fork's tags have no "v" (b1, b1.1, b2, then 1.0), so upstream's
# vX.Y.Z tags, in a clone that has fetched them, are never taken for ours.

# C++ only for Dear ImGui, the in-game menu's (src/menu).
project(jsrf_recomp C CXX)

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

add_compile_definitions(
    WIN32_LEAN_AND_MEAN
    NOMINMAX
)

# Two diagnostics the generated code can carry at every call site.
# RECOMP_ABI_CHECK compares ebx, esi and edi around every call (and, with
# RECOMP_ABI_RESTORE=1 at run time, puts them back); RECOMP_ICALL_FEEDBACK
# records each indirect call's targets for tools/recomp (icall_targets.dump at
# exit). Compiled in, they cost a fifth of the code whether or not anything
# turns them on at run time -- the release binary is 46.0 MB of code with
# them and 36.2 MB without -- so a debug build carries them and a release
# build does not, unless asked for here.
if(CMAKE_BUILD_TYPE STREQUAL "Debug")
    set(_jsrf_diagnostics ON)
else()
    set(_jsrf_diagnostics OFF)
endif()
option(JSRF_ABI_CHECK "Check callee-saved registers around every call" ${_jsrf_diagnostics})
option(JSRF_ICALL_FEEDBACK "Record indirect-call targets for tools/recomp" ${_jsrf_diagnostics})
if(JSRF_ABI_CHECK)
    add_compile_definitions(RECOMP_ABI_CHECK)
endif()
if(JSRF_ICALL_FEEDBACK)
    add_compile_definitions(RECOMP_ICALL_FEEDBACK)
endif()

get_filename_component(JSRF_REPO "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

set(JSRF_GEN_DIR "${CMAKE_CURRENT_SOURCE_DIR}/recomp/gen" CACHE PATH
    "The generated code: a folder named recomp/gen")
if(NOT EXISTS "${JSRF_GEN_DIR}/recomp_types.h")
    message(FATAL_ERROR "No generated code in ${JSRF_GEN_DIR}. Generate it from your "
                        "own default.xbe with tools/recomp (see docs/GETTING_STARTED.md), "
                        "or set JSRF_GEN_DIR.")
endif()
# The generated code carries a copy of templates/runtime/recomp_types.h, the
# runtime's register model (tools/recomp/translator.py writes it beside
# recomp_funcs.h), and the engine compiles against that copy. One made before
# a change to the header would build the engine with the old runtime and
# nothing to say so, so a copy that isn't this tree's header stops the build
# here. Line endings don't count: the translator writes LF, and a checkout
# may have CRLF.
set(_jsrf_types_copy "${JSRF_GEN_DIR}/recomp_types.h")
set(_jsrf_types_header "${JSRF_REPO}/templates/runtime/recomp_types.h")
file(READ "${_jsrf_types_copy}" _jsrf_copy)
file(READ "${_jsrf_types_header}" _jsrf_header)
string(REPLACE "\r\n" "\n" _jsrf_copy "${_jsrf_copy}")
string(REPLACE "\r\n" "\n" _jsrf_header "${_jsrf_header}")
if(NOT "${_jsrf_copy}" STREQUAL "${_jsrf_header}")
    message(FATAL_ERROR "The generated code's recomp_types.h (${_jsrf_types_copy}) isn't "
                        "templates/runtime/recomp_types.h: it was made before a change to "
                        "the runtime's header. Generate it again with tools/recomp "
                        "(see docs/building-on-linux.md, step 4).")
endif()
# So a build already configured checks again when either changes.
set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS
             "${_jsrf_types_copy}" "${_jsrf_types_header}")
unset(_jsrf_copy)
unset(_jsrf_header)
# port/overrides/ includes "recomp/gen/recomp_types.h": the folder two
# levels above the generated code goes on the include path.
get_filename_component(JSRF_GEN_ROOT "${JSRF_GEN_DIR}/../.." ABSOLUTE)

# Which build of the game the generated code is from: us, the standalone US
# disc's, which port/ is written for, or pal, the European one's (which a
# player's translation of the game can be made on, as the Russian one is). For any but us,
# port/ is copied with that build's addresses (tools/retarget), and the copy
# is what is compiled.
set(JSRF_BUILD "us" CACHE STRING "The game's build: us or pal")
set_property(CACHE JSRF_BUILD PROPERTY STRINGS us pal)
if(JSRF_BUILD STREQUAL "us")
    set(JSRF_PORT_DIR "${CMAKE_CURRENT_SOURCE_DIR}")
elseif(JSRF_BUILD STREQUAL "pal")
    find_package(Python3 REQUIRED COMPONENTS Interpreter)
    set(JSRF_PORT_DIR "${CMAKE_CURRENT_BINARY_DIR}/port-${JSRF_BUILD}")
    execute_process(COMMAND "${Python3_EXECUTABLE}" -m tools.retarget ${JSRF_BUILD} "${JSRF_PORT_DIR}"
                    WORKING_DIRECTORY "${JSRF_REPO}" RESULT_VARIABLE _jsrf_retarget_rc)
    if(NOT _jsrf_retarget_rc EQUAL 0)
        message(FATAL_ERROR "tools.retarget couldn't make port/ for the ${JSRF_BUILD} build")
    endif()
    # Made again when port/ or the build's addresses change.
    file(GLOB _jsrf_port_files CONFIGURE_DEPENDS "${CMAKE_CURRENT_SOURCE_DIR}/*.[ch]"
         "${CMAKE_CURRENT_SOURCE_DIR}/overrides/*.[ch]")
    set_property(DIRECTORY APPEND PROPERTY CMAKE_CONFIGURE_DEPENDS ${_jsrf_port_files}
                 "${JSRF_REPO}/tools/retarget/${JSRF_BUILD}.txt" "${JSRF_REPO}/tools/retarget/__main__.py")
else()
    message(FATAL_ERROR "JSRF_BUILD is ${JSRF_BUILD}: us or pal")
endif()
message(STATUS "The game's build: ${JSRF_BUILD}")

set(JSRF_VERSION "" CACHE STRING "Version (default: git describe)")
if(NOT JSRF_VERSION)
    find_package(Git QUIET)
    if(GIT_FOUND)
        execute_process(COMMAND "${GIT_EXECUTABLE}" describe --tags --match "b[0-9]*" --match "[0-9]*" --dirty
                        WORKING_DIRECTORY "${JSRF_REPO}"
                        OUTPUT_VARIABLE _jsrf_describe OUTPUT_STRIP_TRAILING_WHITESPACE
                        ERROR_QUIET RESULT_VARIABLE _jsrf_describe_rc)
        if(_jsrf_describe_rc EQUAL 0)
            set(JSRF_VERSION "${_jsrf_describe}")
        endif()
    endif()
endif()
if(NOT JSRF_VERSION)
    set(JSRF_VERSION "dev")
endif()
message(STATUS "JSRF-PC version: ${JSRF_VERSION}")

# The runtime: everything in this repository outside port/ and launcher/.
add_subdirectory("${JSRF_REPO}" "${CMAKE_BINARY_DIR}/xboxrecomp")

file(GLOB JSRF_GEN_SOURCES CONFIGURE_DEPENDS "${JSRF_GEN_DIR}/*.c")
# The overrides: every .c file of port/overrides/, which the pipeline's
# scan reads with the folder's headers (tools/recomp/manual_scan.py), so
# the two can't differ.
file(GLOB JSRF_OVERRIDE_SOURCES CONFIGURE_DEPENDS "${JSRF_PORT_DIR}/overrides/*.c")

set(JSRF_SOURCES
    main.c
    restart.c
    ${JSRF_OVERRIDE_SOURCES}
    pad.c
    playback.c
    freecam.c
    camera_walls.c
    camera_scenes.c
    keyboard_move.c
    intro.c
    cutscene_skip.c
    missions.c
    missions_menu.c
    photo_mode.c
    music_info.c
    sun_flare.c
    soul_indicator.c
    random_graffiti.c
    random_graffiti_kept.c
    random_graffiti_menu.c
    playback_mark.c
    sound_keep.c
    draw_distance.c
    audio.c
    developer.c
    adx_err.c
    voice_follow.c
    widescreen_hud.c
    widescreen_menus.c
    prompt_buttons.c
    prompt_text.c
    resource_load.c
    cpuprof.c
    pcores.c
    xbe_check.c
    xiso.c
)
list(TRANSFORM JSRF_SOURCES PREPEND "${JSRF_PORT_DIR}/" REGEX "^[^/:]+$")
add_executable(jsrf_recomp ${JSRF_SOURCES} ${JSRF_GEN_SOURCES})
# The warnings of the engine's own files, not the generated code's.
set_source_files_properties(${JSRF_SOURCES} PROPERTIES COMPILE_OPTIONS "-Wall;-Wextra")
string(TOUPPER "${JSRF_BUILD}" _jsrf_build_upper)
target_compile_definitions(jsrf_recomp PRIVATE JSRF_VERSION="${JSRF_VERSION}"
                           JSRF_ENGINE_BUILD=JSRF_BUILD_${_jsrf_build_upper})
target_link_libraries(jsrf_recomp PRIVATE xboxrecomp)
target_include_directories(jsrf_recomp PRIVATE
    "${JSRF_PORT_DIR}"
    "${JSRF_GEN_ROOT}"
    "${JSRF_GEN_DIR}"
)
if(WIN32)
    # The icon, a manifest (UTF-8 file names, a sharp window on a high-DPI
    # screen) and version information, shared with the launcher
    # (launcher/windows).
    enable_language(RC)
    string(REGEX MATCH "^([0-9]+)[.]([0-9]+)[.]([0-9]+)" _jsrf_v "${JSRF_VERSION}")
    if(_jsrf_v)
        set(_jsrf_vnum "${CMAKE_MATCH_1},${CMAKE_MATCH_2},${CMAKE_MATCH_3},0")
    elseif(JSRF_VERSION MATCHES "^([0-9]+)[.]([0-9]+)")
        # Two numbers, as the full release's 1.0: X.Y is X.Y.0.0.
        set(_jsrf_vnum "${CMAKE_MATCH_1},${CMAKE_MATCH_2},0,0")
    elseif(JSRF_VERSION MATCHES "^b([0-9]+)[.]([0-9]+)")
        # A beta: bN.M is 0.0.N.M, and bN is 0.0.N.0.
        set(_jsrf_vnum "0,0,${CMAKE_MATCH_1},${CMAKE_MATCH_2}")
    elseif(JSRF_VERSION MATCHES "^b([0-9]+)")
        set(_jsrf_vnum "0,0,${CMAKE_MATCH_1},0")
    else()
        set(_jsrf_vnum "0,0,0,0")
    endif()
    file(WRITE "${CMAKE_CURRENT_BINARY_DIR}/jsrf_version.h"
         "#define JSRF_VER_NUM ${_jsrf_vnum}\n#define JSRF_VER_STR \"${JSRF_VERSION}\"\n")
    target_sources(jsrf_recomp PRIVATE "${JSRF_REPO}/launcher/windows/resources.rc")
    target_include_directories(jsrf_recomp PRIVATE "${CMAKE_CURRENT_BINARY_DIR}")
    set_source_files_properties("${JSRF_REPO}/launcher/windows/resources.rc" PROPERTIES
        COMPILE_DEFINITIONS "JSRF_ENGINE")
    # An 8 MB stack for the main thread and for the threads the title creates
    # (CreateThread with size 0 takes the image's), as a Linux main thread has:
    # recompiled functions nest as deeply as the guest's calls, and Windows'
    # default is 1 MB.
    find_package(Threads REQUIRED)
    target_link_libraries(jsrf_recomp PRIVATE Threads::Threads winmm dbghelp)
    target_link_options(jsrf_recomp PRIVATE -Wl,--stack,0x800000)
    # The linker map names the function at any jsrf_recomp.exe+offset a crash
    # report prints (kept with a release build, not shipped).
    target_link_options(jsrf_recomp PRIVATE "-Wl,-Map=${CMAKE_CURRENT_BINARY_DIR}/jsrf_recomp.map")
else()
    target_link_libraries(jsrf_recomp PRIVATE pthread m dl)
    target_link_options(jsrf_recomp PRIVATE -rdynamic)
endif()
if(CMAKE_SYSTEM_NAME STREQUAL "Linux" AND TARGET xbox_menu)
    # The menu's C++ needs nothing from the C++ runtime, but CMake links a C
    # program with a C++ library against libstdc++.so anyway: taken
    # statically, nothing of it is pulled in and the engine needs no
    # libstdc++ of the machine it runs on.
    target_link_options(jsrf_recomp PRIVATE -static-libstdc++ -static-libgcc)
endif()
