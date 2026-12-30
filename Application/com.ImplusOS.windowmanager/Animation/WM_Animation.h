#pragma once

#include "../Core/WM_State.h"

#define WM_ANIM_OPEN_MS 220u
#define WM_ANIM_SHOW_MS 180u
#define WM_ANIM_HIDE_MS 140u
#define WM_ANIM_FRAME_MS 200u
#define WM_ANIM_MENU_MS 180u
#define WM_ANIM_WORKSPACE_MS 200u

#define WM_PANEL_OPEN_MS  200u
#define WM_PANEL_CLOSE_MS 150u

static inline float wm_clamp01(float t)
{
    if (t < 0.0f) return 0.0f;
    if (t > 1.0f) return 1.0f;
    return t;
}

float wm_ease_out_cubic(float t);
float wm_ease_in_out_cubic(float t);
float wm_anim_progress(const wm_state_t *state, uint64_t start_ms,
                       uint32_t duration_ms, uint64_t now_ms);

void wm_animation_start(wm_state_t *state, wm_window_t *window,
                        wm_transition_t transition, uint32_t duration_ms);
bool wm_animation_tick(wm_state_t *state, uint64_t now_ms);

void wm_frame_animation_start(wm_state_t *state, wm_window_t *window,
                              wm_rect_t from, uint32_t duration_ms);

bool wm_panel_animation_tick(wm_state_t *state, uint64_t now_ms);

#define WM_SCROLL_WHEEL_PX 96

bool wm_scroll_to(wm_scroll_t *scroll, float target, float max);

void wm_scroll_clamp(wm_scroll_t *scroll, float max);

static inline void wm_scroll_reset(wm_scroll_t *scroll)
{
    if (!scroll) return;
    scroll->pos = 0.0f;
    scroll->target = 0.0f;
    scroll->last_ms = 0u;
}

bool wm_scroll_step(wm_scroll_t *scroll, uint64_t now_ms);

static inline int32_t wm_scroll_offset(const wm_scroll_t *scroll)
{
    return scroll ? (int32_t)(scroll->pos + 0.5f) : 0;
}

static inline bool wm_panel_visible(const wm_panel_anim_t *anim, bool open)
{
    return open || (anim && anim->active);
}

static inline int32_t wm_panel_slide_offset(const wm_panel_anim_t *anim,
                                            wm_rect_t r, int32_t dock_y)
{
    if (!anim || anim->hidden <= 0.0f) return 0;
    int32_t travel = dock_y - r.y + 16;
    if (travel < 0) travel = 0;
    return (int32_t)(anim->hidden * (float)travel + 0.5f);
}

wm_rect_t wm_panel_begin_clip(wm_state_t *state, wm_canvas_t *canvas,
                              const wm_panel_anim_t *anim);
