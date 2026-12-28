#pragma once

#include "../Core/WM_State.h"

bool wm_gpu_init(wm_state_t *state);
bool wm_gpu_active(void);

void wm_gpu_resize(wm_state_t *state);

void wm_gpu_background_changed(void);
void wm_gpu_desktop_changed(wm_rect_t rect);

bool wm_gpu_render(wm_state_t *state, const wm_rect_t *rects, uint32_t count,
                   bool full, bool present_all, uint64_t now_ms);

void wm_gpu_shutdown(void);
void wm_gpu_leave_screen(void);
