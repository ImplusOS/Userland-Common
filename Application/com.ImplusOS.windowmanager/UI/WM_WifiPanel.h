#pragma once

#include "../Core/WM_State.h"

typedef enum {
    WM_WIFI_ACTION_NONE = 0,
    WM_WIFI_ACTION_SELECT,
    WM_WIFI_ACTION_CONNECT_OPEN,
    WM_WIFI_ACTION_CONNECT_PSK,
    WM_WIFI_ACTION_BACK,
    WM_WIFI_ACTION_SCAN,
    WM_WIFI_ACTION_DISCONNECT,
} wm_wifi_action_kind_t;

typedef struct {
    wm_wifi_action_kind_t kind;
    uint32_t index;
} wm_wifi_action_t;

wm_rect_t wm_wifi_panel_rect(const wm_state_t *state);
void wm_wifi_panel_draw(wm_state_t *state, wm_canvas_t *canvas);
wm_wifi_action_t wm_wifi_panel_hit_test(wm_state_t *state, int32_t x, int32_t y);
bool wm_wifi_panel_contains(const wm_state_t *state, int32_t x, int32_t y);

wm_rect_t wm_wifi_panel_list_rect(const wm_state_t *state);

bool wm_wifi_panel_scroll(wm_state_t *state, int32_t delta_px);

bool wm_wifi_panel_input_char(wm_state_t *state, char ch);
bool wm_wifi_panel_input_backspace(wm_state_t *state);

bool wm_wifi_panel_poll(wm_state_t *state, uint64_t now_ms);
