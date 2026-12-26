#pragma once

#include "../Core/WM_State.h"

typedef enum {
    WM_SHOT_SCREEN = 0,
    WM_SHOT_WINDOW,
    WM_SHOT_AREA,
} wm_shot_kind_t;

void wm_screenshot_take(wm_state_t *state, wm_shot_kind_t kind);
bool wm_screenshot_selecting(void);
void wm_screenshot_cancel(wm_state_t *state);
bool wm_screenshot_key(wm_state_t *state, const input_keyboard_event_t *event);
void wm_screenshot_pointer(wm_state_t *state, int32_t x, int32_t y, bool down, bool up);
void wm_screenshot_draw(wm_state_t *state, wm_canvas_t *canvas);
bool wm_screenshot_poll(wm_state_t *state);
