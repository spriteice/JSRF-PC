/* A stand-in for Dear ImGui's OpenGL 3 backend (third_party/imgui/backends),
 * for tests/menu: a draw that draws nothing (the tests read what is drawn
 * from ImGui::GetDrawData, as menu_window_drawn allows). */
#ifndef MENU_TEST_IMGUI_IMPL_OPENGL3_H
#define MENU_TEST_IMGUI_IMPL_OPENGL3_H

#include "imgui.h"

static bool ImGui_ImplOpenGL3_Init(const char *) { return true; }
static void ImGui_ImplOpenGL3_NewFrame(void) { }
static void ImGui_ImplOpenGL3_RenderDrawData(ImDrawData *) { }

#endif
