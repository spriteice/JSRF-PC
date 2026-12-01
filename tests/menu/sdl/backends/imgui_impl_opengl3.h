/* A stand-in for Dear ImGui's OpenGL 3 backend (third_party/imgui/backends),
 * for tests/menu: each draw counted (s_draws), with which of the menu's
 * windows it drew: the busy box (xbox_MenuBusy), the menu's bar, and F9's
 * box (xbox_MenuBox, here the Resolution box test_window.cpp puts up). */
#ifndef MENU_TEST_IMGUI_IMPL_OPENGL3_H
#define MENU_TEST_IMGUI_IMPL_OPENGL3_H

#include "imgui.h"
#include <string.h>

static bool ImGui_ImplOpenGL3_Init(const char *) { return true; }
static void ImGui_ImplOpenGL3_NewFrame(void) { }
static int s_draws, s_drew_busy, s_drew_bar, s_drew_box;
static void ImGui_ImplOpenGL3_RenderDrawData(ImDrawData *dd)
{
    s_draws++;
    s_drew_busy = s_drew_bar = s_drew_box = 0;
    for (int i = 0; i < dd->CmdLists.Size; i++) {
        const char *owner = dd->CmdLists[i]->_OwnerName;
        if (owner && !strcmp(owner, "##busy")) s_drew_busy = 1;
        if (owner && !strcmp(owner, "##MainMenuBar")) s_drew_bar = 1;
        if (owner && !strcmp(owner, "Resolution###box")) s_drew_box = 1;
    }
}

#endif
