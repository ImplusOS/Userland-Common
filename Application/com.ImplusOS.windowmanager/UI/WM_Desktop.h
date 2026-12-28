#pragma once

#include "../Core/WM_State.h"

void wm_desktop_refresh(wm_state_t *state);
void wm_desktop_draw(wm_state_t *state, wm_canvas_t *canvas);
bool wm_desktop_poll(wm_state_t *state, uint64_t now_ms);

void wm_desktop_hover(wm_state_t *state, int32_t x, int32_t y, bool reachable);
void wm_desktop_press(wm_state_t *state, int32_t x, int32_t y, uint64_t now_ms);
bool wm_desktop_grabbed(void);
void wm_desktop_drag(wm_state_t *state, int32_t x, int32_t y);
void wm_desktop_release(wm_state_t *state, int32_t x, int32_t y, bool reachable);
void wm_desktop_open_menu(wm_state_t *state, int32_t x, int32_t y);
bool wm_desktop_key(wm_state_t *state, const input_keyboard_event_t *event);
void wm_desktop_leave(wm_state_t *state);

void wm_desktop_toggle_app(wm_state_t *state, const wm_launcher_app_t *app);

bool wm_desktop_editing(void);
void wm_desktop_insert_text(wm_state_t *state, const char *text);
wm_rect_t wm_desktop_caret(wm_state_t *state);
