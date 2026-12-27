#pragma once

#include "../Core/WM_State.h"

typedef enum {
    WM_LAUNCHER_ACTION_NONE = 0,
    WM_LAUNCHER_ACTION_APP,
    WM_LAUNCHER_ACTION_REBOOT,
    WM_LAUNCHER_ACTION_SHUTDOWN,
    WM_LAUNCHER_ACTION_LOCK,
    WM_LAUNCHER_ACTION_SLEEP,
    WM_LAUNCHER_ACTION_SIGN_OUT,
    WM_LAUNCHER_ACTION_SWITCH_USER
} wm_launcher_action_kind_t;

typedef struct {
    wm_launcher_action_kind_t kind;
    uint32_t app_index;
} wm_launcher_action_t;

wm_rect_t wm_start_menu_rect(const wm_state_t *state);
void wm_start_menu_draw(wm_state_t *state, wm_canvas_t *canvas);

wm_rect_t wm_start_menu_list_rect(const wm_state_t *state);

bool wm_start_menu_app_rect(wm_state_t *state, int32_t app_index, wm_rect_t *out);
wm_launcher_action_t wm_start_menu_hit_test(wm_state_t *state, int32_t x, int32_t y);

bool wm_start_menu_scroll(wm_state_t *state, int32_t delta_px);
bool wm_start_menu_scroll_page(wm_state_t *state, int32_t pages);
void wm_start_menu_clamp_scroll(wm_state_t *state);
bool wm_start_menu_input_char(wm_state_t *state, char ch);
bool wm_start_menu_input_backspace(wm_state_t *state);

bool wm_start_menu_move_selection(wm_state_t *state, int32_t delta);

int32_t wm_start_menu_launch_selected(wm_state_t *state);
