#pragma once

#include "WM_State.h"

void wm_away_wait_for_screen(void);
void wm_away_switch_user(wm_state_t *state);
bool wm_away_poll(wm_state_t *state, uint64_t now_ms);
