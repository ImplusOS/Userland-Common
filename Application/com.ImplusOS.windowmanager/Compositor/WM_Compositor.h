#pragma once

#include "../Core/WM_State.h"

bool wm_compositor_init(wm_state_t *state, uint32_t width, uint32_t height);
#define WM_ZOOM_NONE 100u
#define WM_ZOOM_STEP 50u
#define WM_ZOOM_MAX  800u

bool wm_compositor_zoomed(const wm_state_t *state);
void wm_compositor_zoom(wm_state_t *state, int32_t steps);
bool wm_compositor_resize(wm_state_t *state, uint32_t width, uint32_t height);
void wm_compositor_destroy(wm_compositor_t *compositor);

void wm_compositor_leave_screen(wm_state_t *state);
void wm_compositor_take_screen(wm_state_t *state);
void wm_compositor_generate_background(wm_state_t *state);
void wm_compositor_damage_all(wm_state_t *state);
bool wm_compositor_has_pending_frame(const wm_state_t *state);

bool wm_compositor_pending_is_cursor_only(const wm_state_t *state);
void wm_compositor_render(wm_state_t *state, uint64_t now_ms);

void wm_compositor_draw_wallpaper(wm_state_t *state, wm_canvas_t *canvas);
void wm_compositor_capture(wm_state_t *state, uint32_t *pixels);
void wm_compositor_draw_shell(wm_state_t *state, wm_canvas_t *canvas, uint64_t now_ms);
