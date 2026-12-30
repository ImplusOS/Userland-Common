#pragma once

#include "../Core/WM_State.h"

void wm_scene_init(wm_scene_t *scene);
wm_window_t *wm_scene_find(wm_scene_t *scene, uint32_t id);
int32_t wm_scene_create_window(wm_state_t *state, int32_t owner_pid,
                               wm_rect_t frame, uint32_t background,
                               const char *title);
void wm_scene_destroy_window(wm_state_t *state, uint32_t id);
void wm_scene_destroy_immediate(wm_state_t *state, uint32_t id);

void wm_scene_reap_orphaned_windows(wm_state_t *state);
wm_rect_t wm_scene_maximized_frame(const wm_state_t *state, const wm_window_t *window);
void wm_scene_refit(wm_state_t *state);
void wm_scene_set_frame_for_owner(wm_state_t *state, wm_window_t *window, wm_rect_t frame);
bool wm_scene_set_frame(wm_state_t *state, wm_window_t *window, wm_rect_t frame);
bool wm_scene_set_frame_animated(wm_state_t *state, wm_window_t *window, wm_rect_t frame);
void wm_scene_show(wm_state_t *state, wm_window_t *window);
void wm_scene_minimize(wm_state_t *state, wm_window_t *window);
void wm_scene_restore(wm_state_t *state, wm_window_t *window);
void wm_scene_raise(wm_state_t *state, wm_window_t *window);
void wm_scene_focus(wm_state_t *state, wm_window_t *window);
void wm_scene_drop_focus(wm_state_t *state);
void wm_scene_focus_next(wm_state_t *state, uint32_t excluded_id);
void wm_scene_set_system(wm_state_t *state, wm_window_t *window, bool system);

bool wm_scene_set_parent(wm_state_t *state, wm_window_t *window,
                         wm_window_t *parent, uint32_t flags);

wm_window_t *wm_scene_parent(wm_state_t *state, const wm_window_t *window);

wm_window_t *wm_scene_group_root(wm_state_t *state, wm_window_t *window);

bool wm_scene_group_has_focus(wm_state_t *state, wm_window_t *window);

wm_window_t *wm_scene_input_target(wm_state_t *state, wm_window_t *window);
wm_window_t *wm_scene_hit_test(wm_state_t *state, int32_t x, int32_t y,
                               wm_hit_zone_t *zone);
wm_rect_t wm_window_visual_bounds(const wm_state_t *state, const wm_window_t *window);

void wm_window_mark_visual_damage(wm_state_t *state, const wm_window_t *window);
void wm_window_mark_frame_damage(wm_state_t *state, const wm_window_t *window);
void wm_window_damage_content(wm_state_t *state, wm_window_t *window, wm_rect_t rect);
