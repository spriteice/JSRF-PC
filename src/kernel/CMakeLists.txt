cmake_minimum_required(VERSION 3.20)

# Xbox Kernel Replacement Layer
# Replaces 147 Xbox kernel imports with Win32 equivalents.
# Memory layout, file I/O, threading, synchronization, crypto, HAL.

set(KERNEL_SOURCES
    kernel_path.c
    kernel_rtl.c
    kernel_memory.c
    kernel_file.c
    kernel_mmio.c
    kernel_thread.c
    kernel_sync.c
    kernel_hal.c
    kernel_xbox.c
    kernel_ob.c
    kernel_io.c
    kernel_crypto.c
    kernel_init.c
    kernel_bridge.c
    kernel_sched.c
    kernel_handle.c
    kernel_interrupt.c
    kernel_apc.c
    kernel_timer.c
    kernel_float.c
    nv2a_intr.c
    xbox_memory_layout.c
    xbox_runtime.c
    nv2a_device.c
    recomp_abi.c
    xbox_contig.c
    xbox_heap.c
    xbox_virtual.c
    icall_feedback.c
    recomp_trace.c
    guest_callers.c
    nv2a_pb_scan.c
    nv2a_pb_exec.c
    nv2a_pb_raster.c
    nv2a_pb_fence.c
)

add_library(xbox_kernel STATIC ${KERNEL_SOURCES})

# See src/platform/CMakeLists.txt: resolve src/ relative to this file, not via
# CMAKE_SOURCE_DIR, which is the consuming project's root under add_subdirectory().
get_filename_component(XBOXRECOMP_SRC_DIR "${CMAKE_CURRENT_SOURCE_DIR}/.." ABSOLUTE)

target_include_directories(xbox_kernel PUBLIC
    ${CMAKE_CURRENT_SOURCE_DIR}/../nv2a_gl
    ${CMAKE_CURRENT_SOURCE_DIR}
    ${XBOXRECOMP_SRC_DIR}
)

# The kernel's crypto (kernel_crypto.c) is its own software, with no library
# behind it.
if(WIN32)
    # platform is an INTERFACE target on Windows: it contributes the src/
    # include path that "platform/xbox_winnt.h" resolves against.
    target_link_libraries(xbox_kernel PUBLIC platform kernel32 xbox_nv2a_gl)
else()
    # Linux: platform layer (POSIX host primitives).
    target_link_libraries(xbox_kernel PUBLIC platform xbox_nv2a_gl)
endif()

target_compile_options(xbox_kernel PRIVATE -Wall -Wextra -O2)

target_compile_definitions(xbox_kernel PRIVATE $<$<CONFIG:Debug>:_DEBUG>)
