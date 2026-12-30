#include "WM_Workspace.h"

#include "WM_Node.h"
#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Compositor.h"

static void refresh_away(wm_state_t *state)
{
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *w = state->scene.id_table[id];
        if (w) w->away = !w->is_system && w->workspace != state->scene.workspace;
    }
}

static void focus_something(wm_state_t *state)
{
    wm_window_t *focused = wm_scene_find(&state->scene, state->scene.focused_id);
    if (!focused || !wm_window_on_screen(focused)) wm_scene_focus_next(state, 0u);
    wm_compositor_damage_all(state);
}

void wm_workspace_switch(wm_state_t *state, uint32_t index)
{
    if (!state || index >= WM_WORKSPACE_COUNT || index == state->scene.workspace) return;
    const int32_t dir = (int32_t)index > (int32_t)state->scene.workspace ? 1 : -1;
    state->scene.workspace = index;
    state->input.dragging = false;
    state->input.resizing = false;
    state->input.active_window_id = 0u;
    refresh_away(state);
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *w = state->scene.id_table[id];
        if (!w || w->is_system || w->workspace != index ||
            !wm_window_on_screen(w) || w->close_requested ||
            w->transition != WM_TRANSITION_NONE)
            continue;
        w->transition_offset_x = (float)dir * (float)WM_PX(48);
        wm_animation_start(state, w, WM_TRANSITION_WORKSPACE, WM_ANIM_WORKSPACE_MS);
    }
    focus_something(state);
}

void wm_workspace_place(wm_state_t *state, wm_window_t *window, uint32_t index)
{
    if (!state || !window || window->is_system || index >= WM_WORKSPACE_COUNT) return;
    wm_window_t *root = wm_scene_group_root(state, window);
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *w = state->scene.id_table[id];
        if (w && wm_scene_group_root(state, w) == root) w->workspace = index;
    }
    refresh_away(state);
    focus_something(state);
}

void wm_workspace_step(wm_state_t *state, int32_t step, bool take_window)
{
    if (!state) return;
    const int32_t next = (int32_t)state->scene.workspace + step;
    if (next < 0 || next >= (int32_t)WM_WORKSPACE_COUNT) return;
    wm_window_t *window = wm_scene_find(&state->scene, state->scene.focused_id);
    if (!take_window || !window) {
        wm_workspace_switch(state, (uint32_t)next);
        return;
    }
    wm_workspace_place(state, window, (uint32_t)next);
    wm_workspace_switch(state, (uint32_t)next);
    wm_scene_raise(state, window);
    wm_scene_focus(state, window);
}

bool wm_workspace_used(const wm_state_t *state, uint32_t index)
{
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        const wm_window_t *w = state->scene.id_table[id];
        if (w && w->visible && !w->is_system && !w->close_requested && w->workspace == index) {
            return true;
        }
    }
    return false;
}
