#include "WM_Arrange.h"

#include "WM_Node.h"
#include "../Core/WM_Display.h"

#define EDGE_REACH 4
#define GAP        6u

static uint32_t g_put_away[WM_WORKSPACE_COUNT][WM_MAX_WINDOWS];
static uint32_t g_put_away_count[WM_WORKSPACE_COUNT];

bool wm_arrange_can_resize(const wm_window_t *window)
{
    return window && !window->is_system && window->parent_id == 0u && !window->fixed_size;
}

static wm_rect_t half_frame(const wm_state_t *state, const wm_window_t *window, wm_side_t side)
{
    wm_rect_t frame = wm_scene_maximized_frame(state, window);
    const uint32_t half = (frame.w - GAP) / 2u;
    if (side == WM_SIDE_RIGHT) frame.x += (int32_t)(frame.w - half);
    frame.w = half;
    return frame;
}

static bool same_rect(wm_rect_t a, wm_rect_t b)
{
    return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h;
}

static bool is_half(const wm_state_t *state, const wm_window_t *window)
{
    return same_rect(window->frame, half_frame(state, window, WM_SIDE_LEFT)) ||
           same_rect(window->frame, half_frame(state, window, WM_SIDE_RIGHT));
}

void wm_arrange_toggle_maximize(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window) return;
    if (window->maximized) {
        window->maximized = false;
        wm_scene_set_frame_animated(state, window, window->restore_frame);
        return;
    }
    if (!is_half(state, window)) window->restore_frame = window->frame;
    window->maximized = true;
    wm_scene_set_frame_animated(state, window, wm_scene_maximized_frame(state, window));
}

void wm_arrange_half(wm_state_t *state, wm_window_t *window, wm_side_t side)
{
    if (!wm_arrange_can_resize(window)) return;
    if (!window->maximized && !is_half(state, window)) window->restore_frame = window->frame;
    window->maximized = false;
    wm_scene_set_frame_animated(state, window, half_frame(state, window, side));
}

void wm_arrange_after_drag(wm_state_t *state, wm_window_t *window)
{
    if (window->maximized || !wm_arrange_can_resize(window)) return;
    const wm_rect_t area = wm_display_work_area_for_rect(state, window->frame);
    const int32_t x = (int32_t)state->scene.cursor_x;
    if (window->frame.y <= area.y + EDGE_REACH) {
        wm_arrange_toggle_maximize(state, window);
    } else if (x <= area.x + EDGE_REACH) {
        wm_arrange_half(state, window, WM_SIDE_LEFT);
    } else if (x >= area.x + (int32_t)area.w - 1 - EDGE_REACH) {
        wm_arrange_half(state, window, WM_SIDE_RIGHT);
    }
}

void wm_arrange_step_down(wm_state_t *state, wm_window_t *window)
{
    if (window->maximized) wm_arrange_toggle_maximize(state, window);
    else if (is_half(state, window)) wm_scene_set_frame_animated(state, window, window->restore_frame);
    else wm_scene_minimize(state, window);
}

static bool can_put_away(wm_state_t *state, const wm_window_t *window)
{
    return wm_window_on_screen(window) && !window->is_system && !window->close_requested &&
           window->transition != WM_TRANSITION_MINIMIZE && wm_scene_parent(state, window) == NULL;
}

static uint32_t windows_in_sight(wm_state_t *state, uint32_t *ids)
{
    uint32_t count = 0u;
    for (uint32_t layer = WM_LAYER_NORMAL; layer <= WM_LAYER_FLOATING; ++layer) {
        for (wm_window_t *w = state->scene.layer_bottom[layer]; w; w = w->z_prev)
            if (can_put_away(state, w) && count < WM_MAX_WINDOWS) ids[count++] = w->id;
    }
    return count;
}

void wm_arrange_show_desktop(wm_state_t *state)
{
    const uint32_t workspace = state->scene.workspace;
    uint32_t *ids = g_put_away[workspace];
    static uint32_t in_sight[WM_MAX_WINDOWS];
    const uint32_t count = windows_in_sight(state, in_sight);
    if (count != 0u) {
        for (uint32_t i = 0u; i < count; ++i) {
            ids[i] = in_sight[i];
            wm_scene_minimize(state, wm_scene_find(&state->scene, in_sight[i]));
        }
        g_put_away_count[workspace] = count;
        return;
    }
    for (uint32_t i = 0u; i < g_put_away_count[workspace]; ++i) {
        wm_window_t *window = wm_scene_find(&state->scene, ids[i]);
        if (window && window->minimized && !window->close_requested &&
            window->workspace == workspace) wm_scene_restore(state, window);
    }
    g_put_away_count[workspace] = 0u;
}
