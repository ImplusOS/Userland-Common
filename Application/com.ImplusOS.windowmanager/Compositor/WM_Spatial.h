#pragma once

#include "../Core/WM_State.h"
#include "WM_SpatialScene.h"

void wm_spatial_init(wm_state_t *state);

bool wm_spatial_load_step(wm_state_t *state);

bool wm_spatial_tick(wm_state_t *state, uint64_t now_ms);

bool wm_spatial_flat_rect(const wm_state_t *state, wm_rect_t *out);

bool wm_spatial_ready(wm_state_t *state);

void wm_spatial_draw(wm_state_t *state, wm_canvas_t *canvas);

bool wm_spatial_cpu_stale(void);

void wm_spatial_cpu_give_up(void);

uint32_t wm_spatial_generation(void);
uint32_t wm_spatial_plane_count(void);
const wm_spatial_plane_t *wm_spatial_plane(uint32_t index);

void wm_spatial_plane_offset(uint32_t index, float *dx, float *dy);

bool wm_spatial_needs_frame(void);

void wm_spatial_frame_done(void);
