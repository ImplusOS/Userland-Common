#pragma once

#include "WM_Icons.h"

#define WM_MENU_ITEMS_MAX 16u
#define WM_MENU_NO_ICON   (-1)

typedef struct {
    const char *label;
    int32_t     icon;
    uint32_t    command;
    bool        disabled;
    bool        danger;
    bool        separated;
} wm_menu_item_t;

typedef void (*wm_menu_run_t)(wm_state_t *state, uint32_t command, uint32_t subject);

void wm_menu_open(wm_state_t *state, int32_t x, int32_t y, const wm_menu_item_t *items,
                  uint32_t count, wm_menu_run_t run, uint32_t subject);
void wm_menu_close(wm_state_t *state);
bool wm_menu_is_open(void);
void wm_menu_hover(wm_state_t *state, int32_t x, int32_t y);
void wm_menu_release(wm_state_t *state, int32_t x, int32_t y);
bool wm_menu_contains(int32_t x, int32_t y);
void wm_menu_key(wm_state_t *state, const input_keyboard_event_t *event);
void wm_menu_draw(wm_state_t *state, wm_canvas_t *canvas);
bool wm_menu_tick(wm_state_t *state, uint64_t now_ms);
