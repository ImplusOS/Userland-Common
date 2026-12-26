#pragma once

#include "../Core/WM_State.h"

void wm_workspace_switch(wm_state_t *state, uint32_t index);
void wm_workspace_step(wm_state_t *state, int32_t step, bool take_window);
void wm_workspace_place(wm_state_t *state, wm_window_t *window, uint32_t index);
bool wm_workspace_used(const wm_state_t *state, uint32_t index);
