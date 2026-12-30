#pragma once

#include "../Core/WM_State.h"

typedef void (*wm_key_sink_t)(wm_state_t *state, const input_keyboard_event_t *event);

void wm_sticky_keys_filter(wm_state_t *state, const input_keyboard_event_t *event,
                           wm_key_sink_t sink);
void wm_sticky_keys_clicked(wm_state_t *state, wm_key_sink_t sink);
void wm_sticky_keys_reset(wm_state_t *state);
void wm_sticky_keys_draw(wm_state_t *state, wm_canvas_t *canvas);
bool wm_sticky_keys_tick(wm_state_t *state, uint64_t now_ms);
