#pragma once

#include "../Core/WM_State.h"

typedef enum { WM_SIDE_LEFT = 0, WM_SIDE_RIGHT } wm_side_t;

bool wm_arrange_can_resize(const wm_window_t *window);
void wm_arrange_toggle_maximize(wm_state_t *state, wm_window_t *window);
void wm_arrange_half(wm_state_t *state, wm_window_t *window, wm_side_t side);
void wm_arrange_after_drag(wm_state_t *state, wm_window_t *window);
void wm_arrange_step_down(wm_state_t *state, wm_window_t *window);
void wm_arrange_show_desktop(wm_state_t *state);
