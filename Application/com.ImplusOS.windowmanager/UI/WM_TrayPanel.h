#pragma once

#include "../Core/WM_State.h"

wm_rect_t wm_tray_panel_rect(const wm_state_t *state);
bool wm_tray_panel_contains(const wm_state_t *state, int32_t x, int32_t y);
void wm_tray_panel_draw(wm_state_t *state, wm_canvas_t *canvas);

void wm_tray_panel_toggle(wm_state_t *state, wm_tray_panel_kind_t kind);
void wm_tray_panel_close(wm_state_t *state);

bool wm_tray_panel_press(wm_state_t *state, int32_t x, int32_t y);
void wm_tray_panel_drag(wm_state_t *state, int32_t x);
void wm_tray_panel_release(wm_state_t *state);

void wm_sound_change_volume(wm_state_t *state, int32_t steps);
