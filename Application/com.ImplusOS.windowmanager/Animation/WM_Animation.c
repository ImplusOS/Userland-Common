#include "WM_Animation.h"

#include "../Compositor/WM_Damage.h"
#include "../SceneGraph/WM_Node.h"
#include "../Compositor/WM_Raster.h"
#include "../UI/WM_Taskbar.h"
#include "../UI/WM_StartMenu.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_WifiPanel.h"
#include "../UI/WM_TrayPanel.h"

extern uint64_t get_uptime_ms(void);

float wm_ease_out_cubic(float t)
{
    const float inv = 1.0f - wm_clamp01(t);
    return 1.0f - inv * inv * inv;
}

float wm_ease_in_out_cubic(float t)
{
    const float x = wm_clamp01(t);
    if (x < 0.5f) return 4.0f * x * x * x;
    const float inv = -2.0f * x + 2.0f;
    return 1.0f - inv * inv * inv / 2.0f;
}

float wm_anim_progress(const wm_state_t *state, uint64_t start_ms,
                       uint32_t duration_ms, uint64_t now_ms)
{
    if (!state || state->settings.reduce_motion || duration_ms == 0u) return 1.0f;
    if (now_ms <= start_ms) return 0.0f;
    const uint64_t elapsed = now_ms - start_ms;
    if (elapsed >= duration_ms) return 1.0f;
    return (float)elapsed / (float)duration_ms;
}

static void window_set_scale(wm_window_t *window, float scale_x, float scale_y)
{
    window->visual_scale_x = scale_x;
    window->visual_scale_y = scale_y;
    window->visual_scale = scale_y;
}

void wm_animation_start(wm_state_t *state, wm_window_t *window,
                        wm_transition_t transition, uint32_t duration_ms)
{
    if (!state || !window) return;
    extern uint64_t get_uptime_ms(void);
    wm_window_mark_frame_damage(state, window);
    window->transition = transition;
    window->transition_started_ms = get_uptime_ms();
    if (state->settings.reduce_motion) duration_ms = 1u;
    window->transition_duration_ms = duration_ms == 0u ? 1u : duration_ms;
    if (transition == WM_TRANSITION_SHOW || transition == WM_TRANSITION_RESTORE) {

        window->visual_alpha = 0.0f;
        window_set_scale(window, 0.96f, 0.96f);
        window->visual_offset_x = 0.0f;
        window->visual_offset_y = 12.0f;
    } else if (transition == WM_TRANSITION_WORKSPACE) {
        window->visual_alpha = 0.0f;
        window_set_scale(window, 1.0f, 1.0f);
        window->visual_offset_x = window->transition_offset_x;
        window->visual_offset_y = 0.0f;
    } else {
        window->visual_alpha = 1.0f;
        window_set_scale(window, 1.0f, 1.0f);
        window->visual_offset_x = 0.0f;
        window->visual_offset_y = 0.0f;
    }
    wm_window_mark_frame_damage(state, window);
}

void wm_frame_animation_start(wm_state_t *state, wm_window_t *window,
                              wm_rect_t from, uint32_t duration_ms)
{
    if (!state || !window) return;
    if (from.x == window->frame.x && from.y == window->frame.y &&
        from.w == window->frame.w && from.h == window->frame.h) return;
    window->frame_anim_from = from;
    window->frame_anim_start_ms = get_uptime_ms();
    if (state->settings.reduce_motion) duration_ms = 1u;
    window->frame_anim_duration_ms = duration_ms == 0u ? 1u : duration_ms;
    window->frame_anim_active = true;
}

bool wm_animation_tick(wm_state_t *state, uint64_t now_ms)
{
    if (!state) return false;
    bool active = false;
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *window = state->scene.id_table[id];
        if (!window || window->transition == WM_TRANSITION_NONE) continue;
        active = true;
        wm_rect_t old_bounds = wm_window_visual_bounds(state, window);
        uint64_t elapsed = now_ms - window->transition_started_ms;
        float progress = elapsed >= window->transition_duration_ms ? 1.0f :
            (float)elapsed / (float)window->transition_duration_ms;
        bool appearing = window->transition == WM_TRANSITION_SHOW ||
                         window->transition == WM_TRANSITION_RESTORE ||
                         window->transition == WM_TRANSITION_WORKSPACE;

        float eased = appearing ? wm_ease_out_cubic(progress)
                                : progress * progress * progress;
        if (window->transition == WM_TRANSITION_WORKSPACE) {
            window->visual_alpha = eased;
            window_set_scale(window, 1.0f, 1.0f);
            window->visual_offset_x = window->transition_offset_x * (1.0f - eased);
            window->visual_offset_y = 0.0f;
        } else if (appearing) {
            const float scale = 0.96f + 0.04f * eased;
            window->visual_alpha = eased;
            window_set_scale(window, scale, scale);
            window->visual_offset_x = 0.0f;
            window->visual_offset_y = 12.0f * (1.0f - eased);
        } else if (window->transition == WM_TRANSITION_MINIMIZE) {
            const float scale = 1.0f - 0.08f * eased;
            window->visual_alpha = 1.0f - eased;
            window_set_scale(window, scale, scale);
            window->visual_offset_x = 0.0f;
            window->visual_offset_y = 10.0f * eased;
        } else {
            const float scale = 1.0f - 0.03f * eased;
            window->visual_alpha = 1.0f - eased;
            window_set_scale(window, scale, scale);
            window->visual_offset_x = 0.0f;
            window->visual_offset_y = 8.0f * eased;
        }
        wm_rect_t new_bounds = wm_window_visual_bounds(state, window);
        wm_rect_t merged = wm_rect_union(old_bounds, new_bounds);
        wm_rect_t screen = {0, 0, state->compositor.framebuffer_width,
                            state->compositor.framebuffer_height};
        wm_region_add(&state->compositor.damage, merged, screen);
        if (progress < 1.0f) continue;

        wm_transition_t completed = window->transition;
        window->transition = WM_TRANSITION_NONE;
        if (appearing) {
            window->visual_alpha = 1.0f;
            window_set_scale(window, 1.0f, 1.0f);
            window->visual_offset_x = 0.0f;
            window->visual_offset_y = 0.0f;
        } else if (completed == WM_TRANSITION_CLOSE) {
            wm_scene_destroy_immediate(state, id);
        } else {
            window->visual_alpha = 0.0f;
            window_set_scale(window, 1.0f, 1.0f);
            window->visual_offset_x = 0.0f;
            if (completed == WM_TRANSITION_MINIMIZE) window->minimized = true;

            wm_window_mark_frame_damage(state, window);
        }
    }
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *window = state->scene.id_table[id];
        if (!window || !window->frame_anim_active) continue;
        active = true;
        wm_rect_t old_bounds = wm_window_visual_bounds(state, window);
        const uint64_t elapsed = now_ms >= window->frame_anim_start_ms ?
            now_ms - window->frame_anim_start_ms : 0u;
        const float progress = elapsed >= window->frame_anim_duration_ms ? 1.0f :
            (float)elapsed / (float)window->frame_anim_duration_ms;
        const float eased = wm_ease_in_out_cubic(progress);
        const uint32_t title = window->is_system ? 0u : state->theme.title_height;
        const float from_w = (float)window->frame_anim_from.w;
        const float from_h = (float)(window->frame_anim_from.h + title);
        const float to_w = (float)window->frame.w;
        const float to_h = (float)(window->frame.h + title);
        const float want_w = from_w + (to_w - from_w) * eased;
        const float want_h = from_h + (to_h - from_h) * eased;
        const float want_x = (float)window->frame_anim_from.x +
            (float)(window->frame.x - window->frame_anim_from.x) * eased;
        const float want_y = (float)window->frame_anim_from.y +
            (float)(window->frame.y - window->frame_anim_from.y) * eased;
        window_set_scale(window,
                         to_w > 0.0f ? want_w / to_w : 1.0f,
                         to_h > 0.0f ? want_h / to_h : 1.0f);
        window->visual_offset_x = want_x - (float)window->frame.x -
            (to_w - want_w) * 0.5f;
        window->visual_offset_y = want_y - (float)window->frame.y -
            (to_h - want_h) * 0.5f;
        wm_rect_t new_bounds = wm_window_visual_bounds(state, window);
        wm_rect_t merged = wm_rect_union(old_bounds, new_bounds);
        wm_rect_t screen = {0, 0, state->compositor.framebuffer_width,
                            state->compositor.framebuffer_height};
        wm_region_add(&state->compositor.damage, merged, screen);
        if (progress < 1.0f) continue;
        window->frame_anim_active = false;
        window->visual_scale_x = 0.0f;
        window->visual_scale_y = 0.0f;
        window->visual_offset_x = 0.0f;
        if (window->transition == WM_TRANSITION_NONE) {
            window->visual_scale = 1.0f;
            window->visual_offset_y = 0.0f;
        }
    }
    return active;
}

wm_rect_t wm_panel_begin_clip(wm_state_t *state, wm_canvas_t *canvas,
                              const wm_panel_anim_t *anim)
{
    wm_rect_t old = canvas->clip;
    if (anim && anim->active) {
        wm_rect_t dock = wm_taskbar_rect(state);
        wm_rect_t above = {0, 0, state->compositor.framebuffer_width,
                           dock.y > 0 ? (uint32_t)dock.y : 0u};
        wm_canvas_set_clip(canvas, wm_rect_intersection(old, above));
    }
    return old;
}

typedef wm_rect_t (*panel_rect_fn)(const wm_state_t *state);

static bool tick_panel(wm_state_t *state, wm_panel_anim_t *anim, bool open,
                       panel_rect_fn rect_of, uint64_t now_ms)
{
    if (open != anim->shown) {

        anim->from = anim->active ? anim->hidden : (open ? 1.0f : 0.0f);
        anim->shown = open;
        anim->active = true;
        anim->start_ms = now_ms;
    }
    if (!anim->active) return false;

    wm_rect_t before = rect_of(state);
    const uint32_t duration = state->settings.reduce_motion ? 1u
                            : open ? WM_PANEL_OPEN_MS : WM_PANEL_CLOSE_MS;
    uint64_t elapsed = now_ms - anim->start_ms;
    float t = elapsed >= duration ? 1.0f : (float)elapsed / (float)duration;
    float target = open ? 0.0f : 1.0f;

    float inv = 1.0f - t;
    float eased = open ? 1.0f - inv * inv * inv : t * t;
    anim->hidden = anim->from + (target - anim->from) * eased;
    if (t >= 1.0f) {
        anim->hidden = target;
        anim->active = false;
    }
    wm_rect_t after = rect_of(state);

    wm_rect_t dock = wm_taskbar_rect(state);
    wm_rect_t area = wm_rect_union(before, after);
    area = (wm_rect_t){area.x - WM_PX(16), area.y - WM_PX(12),
                       area.w + WM_PX(32u), area.h + WM_PX(40u)};
    wm_rect_t above = {0, 0, state->compositor.framebuffer_width,
                       dock.y > 0 ? (uint32_t)dock.y : 0u};

    wm_rect_t limit = anim->active ? above :
        (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                    state->compositor.framebuffer_height};
    wm_region_add(&state->compositor.damage, area, limit);
    return true;
}

#define WM_SCROLL_TAU_MS        50.0f

#define WM_SCROLL_FIRST_STEP_MS 16u

static float clamp_scroll(float value, float max)
{
    if (max < 0.0f) max = 0.0f;
    if (value > max) value = max;
    if (value < 0.0f) value = 0.0f;
    return value;
}

bool wm_scroll_to(wm_scroll_t *scroll, float target, float max)
{
    if (!scroll) return false;
    target = clamp_scroll(target, max);
    if (target == scroll->target) return false;
    scroll->target = target;
    return true;
}

void wm_scroll_clamp(wm_scroll_t *scroll, float max)
{
    if (!scroll) return;
    scroll->target = clamp_scroll(scroll->target, max);
    scroll->pos = clamp_scroll(scroll->pos, max);
}

bool wm_scroll_step(wm_scroll_t *scroll, uint64_t now_ms)
{
    if (!scroll) return false;
    float diff = scroll->target - scroll->pos;
    if (diff > -0.5f && diff < 0.5f) {
        scroll->pos = scroll->target;
        scroll->last_ms = 0u;
        return false;
    }
    uint64_t dt = scroll->last_ms != 0u && now_ms > scroll->last_ms ?
        now_ms - scroll->last_ms : 0u;
    if (scroll->last_ms == 0u) dt = WM_SCROLL_FIRST_STEP_MS;
    if (dt == 0u) return true;
    if (dt > 100u) dt = 100u;
    scroll->last_ms = now_ms;
    float k = (float)dt / ((float)dt + WM_SCROLL_TAU_MS);
    scroll->pos += diff * k;
    return true;
}

static bool tick_scroll(wm_state_t *state, wm_scroll_t *scroll, bool visible,
                        panel_rect_fn rect_of, uint64_t now_ms)
{
    if (!visible) {

        scroll->pos = scroll->target;
        scroll->last_ms = 0u;
        return false;
    }
    int32_t before = wm_scroll_offset(scroll);
    bool moving = wm_scroll_step(scroll, now_ms);
    if (wm_scroll_offset(scroll) != before) {
        wm_rect_t r = rect_of(state);
        wm_region_add(&state->compositor.damage, r,
            (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                        state->compositor.framebuffer_height});
    }
    return moving;
}

bool wm_panel_animation_tick(wm_state_t *state, uint64_t now_ms)
{
    if (!state) return false;
    bool a = tick_panel(state, &state->launcher_anim, state->launcher_open,
                        wm_start_menu_rect, now_ms);
    bool b = tick_panel(state, &state->notification_anim,
                        state->notification_center_open,
                        wm_notification_center_rect, now_ms);
    bool c = tick_panel(state, &state->wifi_anim, state->wifi_panel.open,
                        wm_wifi_panel_rect, now_ms);
    bool g = tick_panel(state, &state->tray_anim,
                        state->tray_panel.open != WM_TRAY_PANEL_NONE,
                        wm_tray_panel_rect, now_ms);

    int32_t launcher_before = wm_scroll_offset(&state->launcher_scroll);
    bool d = tick_scroll(state, &state->launcher_scroll,
        wm_panel_visible(&state->launcher_anim, state->launcher_open),
        wm_start_menu_list_rect, now_ms);

    if (state->launcher_open && state->launcher_hover_index >= 0 &&
        wm_scroll_offset(&state->launcher_scroll) != launcher_before) {
        wm_launcher_action_t hit = wm_start_menu_hit_test(state,
            (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
        state->launcher_hover_index = hit.kind == WM_LAUNCHER_ACTION_APP ?
            (int32_t)hit.app_index : -1;
    }
    bool e = tick_scroll(state, &state->notification_center_scroll,
        wm_panel_visible(&state->notification_anim,
                         state->notification_center_open),
        wm_notification_center_list_rect, now_ms);
    bool f = tick_scroll(state, &state->wifi_panel.scroll,
        wm_panel_visible(&state->wifi_anim, state->wifi_panel.open),
        wm_wifi_panel_list_rect, now_ms);
    return a || b || c || d || e || f || g;
}
