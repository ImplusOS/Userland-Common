#pragma once

#include "../Core/WM_State.h"

typedef enum {
    WM_TITLE_BUTTON_CLOSE = 0,
    WM_TITLE_BUTTON_MAXIMIZE,
    WM_TITLE_BUTTON_MINIMIZE,
    WM_TITLE_BUTTON_COUNT
} wm_title_button_t;

void wm_decoration_draw_window(wm_state_t *state, wm_canvas_t *canvas,
                               wm_window_t *window);

wm_rect_t wm_decoration_title_button_rect(const wm_state_t *state,
                                          wm_rect_t frame,
                                          wm_title_button_t which);

uint32_t wm_decoration_radius(const wm_state_t *state, const wm_window_t *window);

uint32_t wm_decoration_title_button_count(const wm_window_t *window);

bool wm_decoration_has_title_buttons(uint32_t frame_width, uint32_t count);
