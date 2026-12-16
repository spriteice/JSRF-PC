cmake_minimum_required(VERSION 3.20)
project(platform C)

# Platform layer
#   xbox_winnt.h   - Win32 / NT type vocabulary (header only)
#   win32_compat.* - POSIX implementation of generic Win32 host primitives
#   host_clock.h   - monotonic host timestamps and elapsed time (header only)
#   hash.h         - FNV-1a and multiplicative hashes (header only)
#   host_info.*    - what the host says about a run, for the log
#   switches.*     - every switch the engine reads, read once (switch_list.h)
#   recomp_log.*   - the log: one call for each piece of it
#
# On Windows the real <windows.h> is used, so the library carries only
# host_info.c, switches.c and recomp_log.c there, with the src/ include
# path. On Linux it also carries the POSIX primitive implementations.

set(CMAKE_C_STANDARD 11)
set(CMAKE_C_STANDARD_REQUIRED ON)

# src/, the directory this one lives in. Resolved relative to here rather than
# via CMAKE_SOURCE_DIR, which points at the *consuming* project's root when a
# game project pulls xboxrecomp in with add_subdirectory() -- the documented
# integration pattern -- and would send "platform/xbox_winnt.h" looking in the
# game's own src/ tree. PROJECT_SOURCE_DIR is no good either: this file
# declares its own project().
get_filename_component(XBOXRECOMP_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

if(WIN32)
    add_library(platform STATIC host_info.c switches.c recomp_log.c)
    target_include_directories(platform PUBLIC ${XBOXRECOMP_SRC_DIR})
    # win32_compat.h is included by name from code shared with POSIX; on
    # Windows it is empty.
    target_include_directories(platform PUBLIC ${CMAKE_CURRENT_SOURCE_DIR})
    # The POSIX-side code paths these hosts share use pthreads (MinGW's
    # winpthreads).
    find_package(Threads REQUIRED)
    target_link_libraries(platform PUBLIC Threads::Threads)
    target_compile_options(platform PRIVATE -Wall -Wextra -O2)
else()
    add_library(platform STATIC win32_compat.c host_info.c switches.c recomp_log.c)
    target_include_directories(platform PUBLIC
        ${XBOXRECOMP_SRC_DIR}
        ${CMAKE_CURRENT_SOURCE_DIR}
    )
    find_package(Threads REQUIRED)
    target_link_libraries(platform PUBLIC Threads::Threads)
    target_compile_options(platform PRIVATE -Wall -Wextra -O2)
endif()
