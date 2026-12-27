#pragma once

#include "../Core/WM_State.h"

void wm_lock_input_seen(wm_state_t *state);

bool wm_lock_possible(void);
bool wm_lock_engage(wm_state_t *state);
bool wm_lock_active(const wm_state_t *state);
void wm_lock_open(wm_state_t *state);
void wm_lock_close_popups(wm_state_t *state);

void wm_lock_key(wm_state_t *state, const input_keyboard_event_t *event);
void wm_lock_press(wm_state_t *state, int32_t x, int32_t y);

bool wm_lock_poll(wm_state_t *state, uint64_t now_ms);

void wm_lock_draw(wm_state_t *state, wm_canvas_t *canvas);
