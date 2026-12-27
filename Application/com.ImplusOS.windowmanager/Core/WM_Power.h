#pragma once

#include "WM_State.h"

void wm_power_input_seen(wm_state_t *state);
bool wm_power_key(wm_state_t *state, const input_keyboard_event_t *event);
void wm_power_suspend(wm_state_t *state);
bool wm_power_poll(wm_state_t *state, uint64_t now_ms, bool frame_pending);
