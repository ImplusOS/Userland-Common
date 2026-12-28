#pragma once

#include "../Core/WM_State.h"

void wm_shell_menu_window(wm_state_t *state, const wm_window_t *window, int32_t x, int32_t y);
void wm_shell_menu_taskbar(wm_state_t *state, int32_t x, int32_t y);
void wm_shell_menu_app(wm_state_t *state, uint32_t app_index, int32_t x, int32_t y);
