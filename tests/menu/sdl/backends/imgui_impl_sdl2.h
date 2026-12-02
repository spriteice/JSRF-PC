/* A stand-in for Dear ImGui's SDL2 backend (third_party/imgui/backends), for
 * tests/menu, beside its SDL.h: the null backend's frame (1920 x 1080,
 * 1/60 s), and the events handed to it dropped (the tests count those
 * menu_window_event hands it). */
#ifndef MENU_TEST_IMGUI_IMPL_SDL2_H
#define MENU_TEST_IMGUI_IMPL_SDL2_H

#include "imgui.h"
#include "backends/imgui_impl_null.h"   /* third_party/imgui's own */
#include <SDL.h>

enum ImGui_ImplSDL2_GamepadMode { ImGui_ImplSDL2_GamepadMode_AutoAll };
static bool ImGui_ImplSDL2_InitForOpenGL(SDL_Window *, void *) { return ImGui_ImplNull_Init(); }
static void ImGui_ImplSDL2_SetGamepadMode(ImGui_ImplSDL2_GamepadMode) { }
static void ImGui_ImplSDL2_NewFrame(void) { ImGui_ImplNull_NewFrame(); }
static bool ImGui_ImplSDL2_ProcessEvent(const SDL_Event *) { return true; }

#endif
