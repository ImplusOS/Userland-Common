#pragma once

#include "WM_State.h"

void wm_settings_init(wm_state_t *state);
void wm_settings_reload(wm_state_t *state);
void wm_settings_load_theme(wm_state_t *state);
void wm_settings_apply_display(const wm_state_t *state);
void wm_settings_store(wm_state_t *state);

void wm_settings_read_volume(wm_state_t *state);
void wm_settings_set_volume(wm_state_t *state, uint32_t percent, bool muted);
void wm_settings_set_ime(wm_state_t *state, bool on);
void wm_settings_set_keyboard(wm_state_t *state, keymap_layout_t layout);
