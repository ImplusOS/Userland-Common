#pragma once

#include "../Core/WM_State.h"
#include <stdbool.h>

void wm_input_handle_keyboard(wm_state_t *state, const ipc_message_t *message);

bool wm_input_poll_raw_mouse(wm_state_t *state);
bool wm_input_poll_raw_keyboard(wm_state_t *state);
