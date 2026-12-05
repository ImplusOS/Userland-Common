#pragma once

#include "../Core/WM_State.h"

void wm_scene_init(wm_scene_t *scene);
wm_window_t *wm_scene_find(wm_scene_t *scene, uint32_t id);
int32_t wm_scene_create_window(wm_state_t *state, int32_t owner_pid,
                               wm_rect_t frame, uint32_t background,
                               const char *title);
void wm_scene_destroy_window(wm_state_t *state, uint32_t id);
void wm_scene_destroy_immediate(wm_state_t *state, uint32_t id);
/* Close every window whose owning process no longer exists. */
void wm_scene_reap_orphaned_windows(wm_state_t *state);
bool wm_scene_set_frame(wm_state_t *state, wm_window_t *window, wm_rect_t frame);
void wm_scene_show(wm_state_t *state, wm_window_t *window);
void wm_scene_minimize(wm_state_t *state, wm_window_t *window);
void wm_scene_restore(wm_state_t *state, wm_window_t *window);
void wm_scene_raise(wm_state_t *state, wm_window_t *window);
void wm_scene_focus(wm_state_t *state, wm_window_t *window);
void wm_scene_focus_next(wm_state_t *state, uint32_t excluded_id);
void wm_scene_set_system(wm_state_t *state, wm_window_t *window, bool system);

/* Dialogs (WM_SET_WINDOW_PARENT). Make `window` a dialog of `parent` with
 * WM_PARENT_* flags, or a top-level again (parent NULL): it is centred over
 * the parent and raised with it. False for a parent that is the window
 * itself or one of its own dialogs. */
bool wm_scene_set_parent(wm_state_t *state, wm_window_t *window,
                         wm_window_t *parent, uint32_t flags);
/* The window `window` is a dialog of, or NULL. */
wm_window_t *wm_scene_parent(wm_state_t *state, const wm_window_t *window);
/* The top-level the window belongs to: itself unless it is a dialog. */
wm_window_t *wm_scene_group_root(wm_state_t *state, wm_window_t *window);
/* True when the focused window is `window` or in the same family. */
bool wm_scene_group_has_focus(wm_state_t *state, wm_window_t *window);
/* The window that takes input meant for `window`: its modal dialog (or
 * that one's) while one is shown, else `window` itself. */
wm_window_t *wm_scene_input_target(wm_state_t *state, wm_window_t *window);
wm_window_t *wm_scene_hit_test(wm_state_t *state, int32_t x, int32_t y,
                               wm_hit_zone_t *zone);
wm_rect_t wm_window_visual_bounds(const wm_state_t *state, const wm_window_t *window);
/* Damage only the window visual. Geometry, content and hover changes do not
 * require repainting the taskbar's full-width dock. */
void wm_window_mark_visual_damage(wm_state_t *state, const wm_window_t *window);
void wm_window_mark_frame_damage(wm_state_t *state, const wm_window_t *window);
void wm_window_damage_content(wm_state_t *state, wm_window_t *window, wm_rect_t rect);
