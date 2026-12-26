#pragma once

#include "../Core/WM_State.h"

void wm_ime_set_enabled(wm_state_t *state, bool on);

bool wm_ime_filter_key(wm_state_t *state, const input_keyboard_event_t *event);

void wm_ime_handle_state(wm_state_t *state, const ipc_message_t *message);
void wm_ime_set_text_cursor(wm_state_t *state, const ipc_message_t *message);

void wm_ime_finish(wm_state_t *state);
bool wm_ime_poll(wm_state_t *state, uint64_t now_ms);

void wm_ime_draw(wm_state_t *state, wm_canvas_t *canvas);
