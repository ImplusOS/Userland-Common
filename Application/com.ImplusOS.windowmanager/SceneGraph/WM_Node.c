#include "WM_Node.h"

#include "../Core/WM_Display.h"
#include "../Decoration/WM_Decoration.h"

#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Damage.h"
#include "../../../../Userland/API/Source/Memory.h"
#include "../../../../Userland/API/Source/Process.h"

#include <stdlib.h>
#include <string.h>

#define WM_LARGE_WINDOW_ANIMATION_PIXELS 500000u

static wm_rect_t screen_bounds(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static wm_rect_t content_bounds(const wm_window_t *window)
{
    return (wm_rect_t){0, 0, window->frame.w, window->frame.h};
}

static bool window_can_use_partial_content_damage(const wm_window_t *window)
{
    if (!window || !window->visible || window->minimized ||
        window->close_requested || window->transition != WM_TRANSITION_NONE)
        return false;
    return window->visual_alpha >= 0.999f &&
           window->visual_scale >= 0.999f &&
           window->visual_scale <= 1.001f &&
           window->visual_offset_y > -0.5f &&
           window->visual_offset_y < 0.5f;
}

static void mark_content_damage_on_screen(wm_state_t *state,
                                          const wm_window_t *window,
                                          wm_rect_t rect)
{
    if (!state || !window) return;
    wm_rect_t clipped = wm_rect_intersection(rect, content_bounds(window));
    if (!clipped.w || !clipped.h) return;

    if (!window_can_use_partial_content_damage(window)) {
        wm_window_mark_visual_damage(state, window);
        return;
    }

    if (!window->is_system) {
        wm_rect_t visible_content = {
            0,
            0,
            window->frame.w > 2u ? window->frame.w - 2u : 0u,
            window->frame.h > 2u ? window->frame.h - 2u : 0u
        };
        clipped = wm_rect_intersection(clipped, visible_content);
        if (!clipped.w || !clipped.h) return;
    }

    wm_rect_t screen = {
        window->frame.x + clipped.x,
        window->frame.y +
            (int32_t)(window->is_system ? 0u : state->theme.title_height) +
            clipped.y,
        clipped.w,
        clipped.h
    };

    if (!window->is_system) {
        ++screen.x;
        ++screen.y;
    }

    wm_region_add(&state->compositor.damage, screen, screen_bounds(state));
}

static void layer_remove(wm_scene_t *scene, wm_window_t *window)
{
    wm_layer_t layer = window->layer;
    if (window->z_prev) window->z_prev->z_next = window->z_next;
    else scene->layer_top[layer] = window->z_next;
    if (window->z_next) window->z_next->z_prev = window->z_prev;
    else scene->layer_bottom[layer] = window->z_prev;
    window->z_prev = NULL;
    window->z_next = NULL;
}

static void layer_push_top(wm_scene_t *scene, wm_window_t *window, wm_layer_t layer)
{
    window->layer = layer;
    window->z_prev = NULL;
    window->z_next = scene->layer_top[layer];
    if (scene->layer_top[layer]) scene->layer_top[layer]->z_prev = window;
    else scene->layer_bottom[layer] = window;
    scene->layer_top[layer] = window;
}

void wm_scene_init(wm_scene_t *scene)
{
    if (scene) memset(scene, 0, sizeof(*scene));
}

wm_window_t *wm_scene_find(wm_scene_t *scene, uint32_t id)
{
    if (!scene || id == 0u || id > WM_MAX_WINDOWS) return NULL;
    return scene->id_table[id];
}

/* ------------------------------------------------------------ dialogs
 *
 * A window may belong to another one (WM_SET_WINDOW_PARENT): a dialog and
 * the window it was opened from. A parent and everything under it is a
 * family that is raised, minimized and restored together, with the
 * dialogs always above the parent; a modal dialog also takes the parent's
 * input for as long as it is shown. */

static bool window_shown(const wm_window_t *window)
{
    return window->visible && !window->minimized && !window->close_requested &&
           window->transition != WM_TRANSITION_MINIMIZE;
}

wm_window_t *wm_scene_parent(wm_state_t *state, const wm_window_t *window)
{
    if (!state || !window || window->parent_id == 0u) return NULL;
    return wm_scene_find(&state->scene, window->parent_id);
}

wm_window_t *wm_scene_group_root(wm_state_t *state, wm_window_t *window)
{
    /* wm_scene_set_parent() refuses a cycle; the bound is only a guard. */
    for (uint32_t depth = 0u; window && depth < WM_MAX_WINDOWS; ++depth) {
        wm_window_t *parent = wm_scene_parent(state, window);
        if (!parent) return window;
        window = parent;
    }
    return window;
}

bool wm_scene_group_has_focus(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window) return false;
    wm_window_t *focused = wm_scene_find(&state->scene, state->scene.focused_id);
    return focused &&
           wm_scene_group_root(state, focused) == wm_scene_group_root(state, window);
}

/* The topmost shown modal dialog of `parent`, or NULL. */
static wm_window_t *modal_child(wm_state_t *state, const wm_window_t *parent)
{
    for (int layer = (int)WM_LAYER_COUNT - 1; layer >= 0; --layer) {
        for (wm_window_t *window = state->scene.layer_top[layer];
             window; window = window->z_next) {
            if (window->parent_id == parent->id && window->modal &&
                window_shown(window))
                return window;
        }
    }
    return NULL;
}

wm_window_t *wm_scene_input_target(wm_state_t *state, wm_window_t *window)
{
    if (!state) return window;
    for (uint32_t depth = 0u; window && depth < WM_MAX_WINDOWS; ++depth) {
        wm_window_t *dialog = modal_child(state, window);
        if (!dialog) break;
        window = dialog;
    }
    return window;
}

wm_rect_t wm_window_visual_bounds(const wm_state_t *state, const wm_window_t *window)
{
    if (!state || !window) return (wm_rect_t){0, 0, 0, 0};
    float scale = window->visual_scale;
    if (scale <= 0.0f) scale = 1.0f;
    uint32_t title_height = window->is_system ? 0u : state->theme.title_height;
    uint32_t total_height = window->frame.h + title_height;
    uint32_t width = (uint32_t)((float)window->frame.w * scale);
    uint32_t height = (uint32_t)((float)total_height * scale);
    int32_t x = window->frame.x + (int32_t)((window->frame.w - width) / 2u);
    int32_t y = window->frame.y + (int32_t)((total_height - height) / 2u) +
                (int32_t)window->visual_offset_y;
    uint32_t margin = window->is_system ? 0u :
        state->theme.shadow_size * 2u + 6u;
    return (wm_rect_t){
        x - (int32_t)margin,
        y - (int32_t)margin,
        width + margin * 2u,
        height + margin * 2u
    };
}

void wm_window_mark_visual_damage(wm_state_t *state, const wm_window_t *window)
{
    if (!state || !window) return;
    wm_region_add(&state->compositor.damage, wm_window_visual_bounds(state, window),
                  screen_bounds(state));
}

void wm_window_mark_frame_damage(wm_state_t *state, const wm_window_t *window)
{
    if (!state || !window) return;
    wm_window_mark_visual_damage(state, window);
    uint32_t dock_height = state->theme.dock_height + WM_DOCK_MARGIN * 2u;
    wm_region_add(&state->compositor.damage,
        (wm_rect_t){0, (int32_t)(state->compositor.framebuffer_height - dock_height),
                    state->compositor.framebuffer_width, dock_height},
        screen_bounds(state));
}

static bool allocate_surface(wm_window_t *window, uint32_t width, uint32_t height,
                             bool preserve)
{
    uint64_t bytes64 = (uint64_t)width * (uint64_t)height * sizeof(uint32_t);
    if (width == 0u || height == 0u || bytes64 > WM_SURFACE_MAX_BYTES ||
        bytes64 > SIZE_MAX) return false;
    int32_t shared_memory_handle =
        os_shared_memory_create((uint32_t)bytes64);
    if (shared_memory_handle < 0) return false;
    uint32_t *surface =
        (uint32_t *)os_shared_memory_map(shared_memory_handle);
    if (!surface ||
        os_shared_memory_grant(shared_memory_handle, window->owner_pid) < 0) {
        if (surface)
            (void)os_shared_memory_unmap(shared_memory_handle, surface);
        (void)os_shared_memory_close(shared_memory_handle);
        return false;
    }
    for (uint32_t col = 0u; col < width; ++col) surface[col] = window->bg_color;
    for (uint32_t row = 1u; row < height; ++row)
        memcpy(&surface[row * width], &surface[0], (size_t)width * sizeof(uint32_t));

    if (preserve && window->surface) {
        uint32_t copy_width = wm_min_u32(width, window->frame.w);
        uint32_t copy_height = wm_min_u32(height, window->frame.h);
        for (uint32_t row = 0; row < copy_height; ++row) {
            memcpy(&surface[row * width], &window->surface[row * window->frame.w],
                   (size_t)copy_width * sizeof(uint32_t));
        }
    }
    if (window->surface_shared_memory_handle > 0) {
        (void)os_shared_memory_unmap(window->surface_shared_memory_handle,
                                     window->surface);
        (void)os_shared_memory_close(window->surface_shared_memory_handle);
    } else {
        free(window->surface);
    }
    window->surface = surface;
    window->surface_bytes = (uint32_t)bytes64;
    window->surface_shared_memory_handle = shared_memory_handle;
    return true;
}

static bool window_should_animate_show(wm_rect_t frame)
{
    uint64_t pixels = (uint64_t)frame.w * (uint64_t)frame.h;
    return pixels < WM_LARGE_WINDOW_ANIMATION_PIXELS;
}

/*
 * Put a new window somewhere it is entirely usable.
 *
 * A client asks for a size and, almost always, the default position every
 * one of them asks for -- so without this they all land in the same place,
 * and any window taller than the work area runs under the taskbar with its
 * status bar and last row of controls off the screen. The frame is shrunk
 * to what the work area can hold (title bar included, since that is part of
 * what is on screen) and then nudged inside it, cascading so the second
 * window does not land exactly on the first.
 */
static void fit_into_work_area(wm_state_t *state, wm_rect_t *frame)
{
    static uint32_t cascade;

    wm_rect_t area = wm_display_work_area_for_rect(state, *frame);
    if (area.w == 0u || area.h == 0u) return;

    uint32_t chrome = state->theme.title_height;
    uint32_t max_w = area.w > 16u ? area.w - 16u : area.w;
    uint32_t max_h = area.h > chrome + 16u ? area.h - chrome - 16u : area.h;
    if (frame->w > max_w) frame->w = max_w;
    if (frame->h > max_h) frame->h = max_h;

    int32_t step = (int32_t)((cascade % 5u) * 28u);
    ++cascade;
    frame->x += step;
    frame->y += step;

    int32_t right = area.x + (int32_t)area.w;
    int32_t bottom = area.y + (int32_t)area.h;
    if (frame->x + (int32_t)frame->w > right)
        frame->x = right - (int32_t)frame->w;
    if (frame->y + (int32_t)frame->h + (int32_t)chrome > bottom)
        frame->y = bottom - (int32_t)frame->h - (int32_t)chrome;
    if (frame->x < area.x) frame->x = area.x;
    if (frame->y < area.y + (int32_t)chrome) frame->y = area.y + (int32_t)chrome;
}

int32_t wm_scene_create_window(wm_state_t *state, int32_t owner_pid,
                               wm_rect_t frame, uint32_t background,
                               const char *title)
{
    if (!state || owner_pid <= 0 || frame.w < 1u || frame.h < 1u ||
        state->scene.window_count >= WM_MAX_WINDOWS) return -1;
    uint32_t max_width = wm_max_u32(state->compositor.framebuffer_width * 2u, 4096u);
    uint32_t max_height = wm_max_u32(state->compositor.framebuffer_height * 2u, 4096u);
    if (frame.w > max_width) frame.w = max_width;
    if (frame.h > max_height) frame.h = max_height;
    fit_into_work_area(state, &frame);
    uint32_t id = 0u;
    for (uint32_t candidate = 1u; candidate <= WM_MAX_WINDOWS; ++candidate) {
        if (!state->scene.id_table[candidate]) {
            id = candidate;
            break;
        }
    }
    if (id == 0u) return -1;

    wm_window_t *window = (wm_window_t *)malloc(sizeof(*window));
    if (!window) return -1;
    memset(window, 0, sizeof(*window));
    window->id = id;
    window->owner_pid = owner_pid;
    {
        process_info_t owner;
        if (get_process_info(owner_pid, &owner) >= 0 && owner.pid == owner_pid) {
            memcpy(window->owner_name, owner.name, sizeof(window->owner_name));
            window->owner_name[sizeof(window->owner_name) - 1u] = '\0';
        }
    }
    window->frame = frame;
    window->restore_frame = frame;
    window->bg_color = background | 0xFF000000u;
    window->visible = true;
    window->layer = WM_LAYER_NORMAL;
    bool animate_show = window_should_animate_show(frame);
    window->visual_alpha = animate_show ? 0.0f : 1.0f;
    window->visual_scale = 1.0f;
    window->visual_offset_y = animate_show ? 12.0f : 0.0f;
    if (title) strncpy(window->title, title, sizeof(window->title) - 1u);
    if (!allocate_surface(window, frame.w, frame.h, false)) {
        free(window);
        return -1;
    }
    state->scene.id_table[id] = window;
    ++state->scene.window_count;
    layer_push_top(&state->scene, window, WM_LAYER_NORMAL);
    wm_scene_focus(state, window);
    if (animate_show) {
        wm_animation_start(state, window, WM_TRANSITION_SHOW, WM_ANIM_OPEN_MS);
    }
    wm_window_mark_frame_damage(state, window);
    return (int32_t)id;
}

/* Where the focus goes when `window`, already closing, gives it up: back to
 * the window it is a dialog of, else to the topmost other window. */
static void focus_after_close(wm_state_t *state, uint32_t id, wm_window_t *parent)
{
    if (parent && window_shown(parent)) wm_scene_focus(state, parent);
    else wm_scene_focus_next(state, id);
}

void wm_scene_destroy_immediate(wm_state_t *state, uint32_t id)
{
    wm_window_t *window = wm_scene_find(&state->scene, id);
    if (!window) return;
    wm_window_t *parent = wm_scene_parent(state, window);
    wm_window_mark_frame_damage(state, window);
    layer_remove(&state->scene, window);
    state->scene.id_table[id] = NULL;
    --state->scene.window_count;
    /* Its dialogs become top-levels: the id is free to be reused, and a
     * dialog must not end up belonging to whatever window gets it next. */
    for (uint32_t i = 1u; i <= WM_MAX_WINDOWS; ++i) {
        wm_window_t *child = state->scene.id_table[i];
        if (child && child->parent_id == id) {
            child->parent_id = 0u;
            child->modal = false;
            wm_window_mark_frame_damage(state, child);
        }
    }
    for (uint32_t i = 0; i < state->scene.input_sub_count;) {
        if (state->scene.input_subs[i].window_id == id) {
            state->scene.input_subs[i] =
                state->scene.input_subs[--state->scene.input_sub_count];
        } else {
            ++i;
        }
    }
    if (state->scene.focused_id == id) state->scene.focused_id = 0u;
    int32_t owner_pid = window->owner_pid;
    /* An owner that hosts other programs' windows outlives any one of them:
     * it has its own cleanup to do (the X server behind them, say). */
    bool spare_owner = window->owner_handles_close;
    if (window->owner_pid > 0) {
        wm_msg_header_t destroyed = {
            .type = WM_WINDOW_DESTROYED,
            .request_id = 0u,
            .window_id = id,
        };
        ipc_send_message(window->owner_pid, &destroyed, sizeof(destroyed));
    }
    if (window->surface_shared_memory_handle > 0) {
        (void)os_shared_memory_unmap(window->surface_shared_memory_handle,
                                     window->surface);
        (void)os_shared_memory_close(window->surface_shared_memory_handle);
    } else {
        free(window->surface);
    }
    free(window->shadow_mask);
    free(window);
    if (state->scene.focused_id == 0u) focus_after_close(state, id, parent);

    if (owner_pid > 0 && owner_pid != process_get_current_pid() && !spare_owner) {
        bool has_other = false;
        for (uint32_t i = 1u; i <= WM_MAX_WINDOWS; ++i) {
            if (state->scene.id_table[i] && state->scene.id_table[i]->owner_pid == owner_pid) {
                has_other = true;
                break;
            }
        }
        if (!has_other) {
            process_kill(owner_pid);
        }
    }
}

/* A window outlives its owner when the owner dies without destroying it --
 * killed, or crashed. Such a window can never be closed again: its close
 * button goes to the owner (WM_CLOSE_REQUESTED, for a launcher that hosts
 * another program) and nobody is there to answer. Close it ourselves. The
 * owner pid is cleared first, so the close neither messages nor kills a
 * process that has since been given the same pid. */
void wm_scene_reap_orphaned_windows(wm_state_t *state)
{
    if (!state) return;
    int32_t self = process_get_current_pid();
    for (uint32_t i = 1u; i <= WM_MAX_WINDOWS; ++i) {
        wm_window_t *window = state->scene.id_table[i];
        if (!window || window->owner_pid <= 0 || window->owner_pid == self ||
            window->close_requested) {
            continue;
        }
        process_info_t owner;
        bool gone = get_process_info(window->owner_pid, &owner) < 0 ||
                    owner.pid != window->owner_pid ||
                    owner.state == 0u /* unused */ ||
                    owner.state == 3u /* dead */ ||
                    owner.state == 5u /* zombie */ ||
                    (window->owner_name[0] != '\0' &&
                     strncmp(owner.name, window->owner_name,
                             sizeof(window->owner_name)) != 0);
        if (!gone) continue;
        window->owner_pid = 0;
        window->owner_handles_close = false;
        wm_scene_destroy_window(state, window->id);
    }
}

void wm_scene_destroy_window(wm_state_t *state, uint32_t id)
{
    wm_window_t *window = wm_scene_find(&state->scene, id);
    if (!window || window->close_requested) return;
    if (window->owner_handles_close && !window->owner_destroying &&
        window->owner_pid > 0) {
        /* The owner decides: it may ask the program inside to close, which
         * may in turn ask the user whether to save. It destroys the window
         * itself once that has happened. */
        wm_msg_header_t request = {
            .type = WM_CLOSE_REQUESTED,
            .request_id = 0u,
            .window_id = id,
        };
        ipc_send_message(window->owner_pid, &request, sizeof(request));
        return;
    }
    window->close_requested = true;
    if (state->scene.focused_id == id)
        focus_after_close(state, id, wm_scene_parent(state, window));
    wm_animation_start(state, window, WM_TRANSITION_CLOSE, WM_ANIM_HIDE_MS);
}

bool wm_scene_set_frame(wm_state_t *state, wm_window_t *window, wm_rect_t frame)
{
    if (!state || !window) return false;
    if (frame.w < WM_MIN_WINDOW_WIDTH) frame.w = WM_MIN_WINDOW_WIDTH;
    if (frame.h < WM_MIN_WINDOW_HEIGHT) frame.h = WM_MIN_WINDOW_HEIGHT;
    uint32_t max_width = wm_max_u32(state->compositor.framebuffer_width * 2u, 4096u);
    uint32_t max_height = wm_max_u32(state->compositor.framebuffer_height * 2u, 4096u);
    if (frame.w > max_width) frame.w = max_width;
    if (frame.h > max_height) frame.h = max_height;
    /* Deliberately not fitted to the work area: this is the explicit
     * move/resize path, and a window the user has dragged half off the edge
     * is where the user put it. */

    bool size_changed = frame.w != window->frame.w || frame.h != window->frame.h;

    wm_window_mark_visual_damage(state, window);
    if (size_changed && !allocate_surface(window, frame.w, frame.h, true))
        return false;
    window->frame = frame;
    wm_region_reset(&window->damage);
    wm_region_add_full(&window->damage);
    wm_window_mark_visual_damage(state, window);
    /* allocate_surface() replaced the shared-memory object the owner mapped:
     * its handle is closed and the surface the compositor now reads from is a
     * different one. A client that is not told keeps drawing into the buffer
     * it mapped at creation time and its window stops updating for good, so
     * this is the one part of a resize the owner must hear about. */
    if (size_changed && window->owner_pid > 0) {
        wm_window_resized_t resized = {
            .header = {
                .type = WM_WINDOW_RESIZED,
                .request_id = 0u,
                .window_id = window->id,
            },
            .width = frame.w,
            .height = frame.h,
        };
        ipc_send_message(window->owner_pid, &resized, sizeof(resized));
    }
    return true;
}

void wm_scene_show(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window) return;
    window->visible = true;
    window->minimized = false;
    window->close_requested = false;
    wm_animation_start(state, window, WM_TRANSITION_SHOW, WM_ANIM_SHOW_MS);
}

/* A window goes down with its family: minimizing a dialog minimizes the
 * window it belongs to, and that window takes all of its dialogs along. */
void wm_scene_minimize(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window || window->minimized) return;
    wm_window_t *root = wm_scene_group_root(state, window);
    bool had_focus = wm_scene_group_has_focus(state, root);
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *member = state->scene.id_table[id];
        if (!member || !member->visible || member->minimized ||
            member->close_requested ||
            member->transition == WM_TRANSITION_MINIMIZE ||
            wm_scene_group_root(state, member) != root)
            continue;
        wm_animation_start(state, member, WM_TRANSITION_MINIMIZE, WM_ANIM_HIDE_MS);
    }
    /* After the transitions have started: wm_scene_focus_next() passes over
     * a window on its way down, so no member of the family takes it. */
    if (had_focus) wm_scene_focus_next(state, 0u);
}

void wm_scene_restore(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window) return;
    wm_window_t *root = wm_scene_group_root(state, window);
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *member = state->scene.id_table[id];
        if (!member || member->close_requested ||
            wm_scene_group_root(state, member) != root)
            continue;
        bool hidden = member->minimized || !member->visible ||
                      member->transition == WM_TRANSITION_MINIMIZE;
        member->visible = true;
        member->minimized = false;
        if (hidden)
            wm_animation_start(state, member, WM_TRANSITION_RESTORE, WM_ANIM_SHOW_MS);
    }
    wm_scene_raise(state, window);
    wm_scene_focus(state, window);
}

static void raise_one(wm_state_t *state, wm_window_t *window)
{
    if (state->scene.layer_top[window->layer] == window) return;
    wm_window_mark_frame_damage(state, window);
    wm_layer_t layer = window->layer;
    layer_remove(&state->scene, window);
    layer_push_top(&state->scene, window, layer);
    wm_window_mark_frame_damage(state, window);
}

/* Bring the dialogs of `parent` (and theirs) above it, keeping their
 * order among themselves. */
static void raise_children(wm_state_t *state, const wm_window_t *parent,
                           uint32_t depth)
{
    if (depth >= 8u) return;
    uint32_t ids[WM_MAX_WINDOWS];
    uint32_t count = 0u;
    for (int layer = 0; layer < (int)WM_LAYER_COUNT; ++layer) {
        for (wm_window_t *window = state->scene.layer_bottom[layer];
             window && count < WM_MAX_WINDOWS; window = window->z_prev) {
            if (window->parent_id == parent->id) ids[count++] = window->id;
        }
    }
    for (uint32_t i = 0u; i < count; ++i) {
        wm_window_t *child = wm_scene_find(&state->scene, ids[i]);
        if (!child) continue;
        raise_one(state, child);
        raise_children(state, child, depth + 1u);
    }
}

/* Raising any member raises the whole family, parent first and dialogs
 * above it; the window asked for ends up on top of its siblings. */
void wm_scene_raise(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window) return;
    wm_window_t *root = wm_scene_group_root(state, window);
    raise_one(state, root);
    raise_children(state, root, 0u);
    if (window != root) {
        raise_one(state, window);
        raise_children(state, window, 0u);
    }
}

void wm_scene_focus(wm_state_t *state, wm_window_t *window)
{
    if (!state || !window || window->close_requested) return;
    /* A window with a modal dialog open hands the focus on to the dialog. */
    window = wm_scene_input_target(state, window);
    wm_window_t *old = wm_scene_find(&state->scene, state->scene.focused_id);
    if (old == window) return;
    if (old) {
        old->has_focus = false;
        wm_window_mark_frame_damage(state, old);
    }
    window->has_focus = true;
    state->scene.focused_id = window->id;
    wm_window_mark_frame_damage(state, window);
}

void wm_scene_focus_next(wm_state_t *state, uint32_t excluded_id)
{
    if (!state) return;
    wm_window_t *old = wm_scene_find(&state->scene, state->scene.focused_id);
    if (old) {
        old->has_focus = false;
        wm_window_mark_frame_damage(state, old);
    }
    state->scene.focused_id = 0u;
    for (int layer = (int)WM_LAYER_FLOATING; layer >= (int)WM_LAYER_NORMAL; --layer) {
        for (wm_window_t *window = state->scene.layer_top[layer];
             window; window = window->z_next) {
            if (window->id != excluded_id && window_shown(window)) {
                wm_scene_focus(state, window);
                return;
            }
        }
    }
}

static void center_on_parent(wm_state_t *state, wm_window_t *window,
                             const wm_window_t *parent)
{
    int32_t title = (int32_t)state->theme.title_height;
    int32_t parent_h = (int32_t)parent->frame.h + (parent->is_system ? 0 : title);
    int32_t window_h = (int32_t)window->frame.h + (window->is_system ? 0 : title);
    wm_rect_t frame = window->frame;
    frame.x = parent->frame.x +
              ((int32_t)parent->frame.w - (int32_t)frame.w) / 2;
    frame.y = parent->frame.y + (parent_h - window_h) / 2;
    wm_rect_t area = wm_display_work_area_for_rect(state, parent->frame);
    if (area.w != 0u && area.h != 0u) {
        int32_t right = area.x + (int32_t)area.w;
        int32_t bottom = area.y + (int32_t)area.h;
        if (frame.x + (int32_t)frame.w > right) frame.x = right - (int32_t)frame.w;
        if (frame.y + window_h > bottom) frame.y = bottom - window_h;
        if (frame.x < area.x) frame.x = area.x;
        if (frame.y < area.y) frame.y = area.y;
    }
    window->restore_frame = frame;
    (void)wm_scene_set_frame(state, window, frame);
}

bool wm_scene_set_parent(wm_state_t *state, wm_window_t *window,
                         wm_window_t *parent, uint32_t flags)
{
    if (!state || !window) return false;
    if (parent) {
        /* Not under itself, directly or through its own dialogs. */
        uint32_t depth = 0u;
        for (wm_window_t *p = parent; p; p = wm_scene_parent(state, p)) {
            if (p == window || ++depth > WM_MAX_WINDOWS) return false;
        }
    }
    wm_window_mark_frame_damage(state, window);  /* the taskbar entry too */
    window->parent_id = parent ? parent->id : 0u;
    window->modal = parent != NULL && (flags & WM_PARENT_MODAL) != 0u;
    window->fixed_size = (flags & WM_PARENT_FIXED_SIZE) != 0u;
    if (parent) {
        /* A dialog is neither maximized nor snapped. */
        window->maximized = false;
        center_on_parent(state, window, parent);
        wm_scene_raise(state, window);
        /* A modal dialog takes the focus from the family it now blocks. */
        wm_window_t *focused = wm_scene_find(&state->scene, state->scene.focused_id);
        if (focused && wm_scene_input_target(state, focused) != focused)
            wm_scene_focus(state, focused);
    }
    wm_window_mark_frame_damage(state, window);
    return true;
}

/*
 * "System" means chrome: no decoration and no taskbar entry, for a surface
 * that is not an application window -- the Wayland session's output is the
 * one thing in the tree that is.
 *
 * It does NOT mean unreachable. This used to push such a window onto the
 * panel layer and refuse it focus, which pinned it above every application
 * and, because the compositor only routes input to the focused window, cut
 * it off from the keyboard and mouse entirely: a hosted Wayland session
 * came up visible and dead. A system window stacks and focuses like any
 * other; it just is not drawn a frame or listed on the bar.
 */
void wm_scene_set_system(wm_state_t *state, wm_window_t *window, bool system)
{
    if (!state || !window || window->is_system == system) return;
    wm_window_mark_frame_damage(state, window);
    layer_remove(&state->scene, window);
    window->is_system = system;
    layer_push_top(&state->scene, window, WM_LAYER_NORMAL);
    wm_window_mark_frame_damage(state, window);
}

static bool point_in_rect(int32_t x, int32_t y, wm_rect_t rect)
{
    return x >= rect.x && y >= rect.y &&
           (int64_t)x < (int64_t)rect.x + rect.w &&
           (int64_t)y < (int64_t)rect.y + rect.h;
}

static wm_hit_zone_t window_zone(const wm_state_t *state,
                                 const wm_window_t *window, int32_t x, int32_t y)
{
    if (window->is_system) return WM_HIT_CONTENT;
    int32_t local_x = x - window->frame.x;
    int32_t local_y = y - window->frame.y;
    int32_t right = (int32_t)window->frame.w - local_x;
    int32_t total_height = (int32_t)(state->theme.title_height + window->frame.h);
    int32_t bottom = total_height - local_y;
    const int32_t edge = 7;
    bool resizable = !window->fixed_size;
    bool left_edge = resizable && local_x <= edge;
    bool right_edge = resizable && right <= edge;
    bool top_edge = resizable && local_y <= edge;
    bool bottom_edge = resizable && bottom <= edge;
    if (top_edge && left_edge) return WM_HIT_RESIZE_TOP_LEFT;
    if (top_edge && right_edge) return WM_HIT_RESIZE_TOP_RIGHT;
    if (bottom_edge && left_edge) return WM_HIT_RESIZE_BOTTOM_LEFT;
    if (bottom_edge && right_edge) return WM_HIT_RESIZE_BOTTOM_RIGHT;
    if (left_edge) return WM_HIT_RESIZE_LEFT;
    if (right_edge) return WM_HIT_RESIZE_RIGHT;
    if (top_edge) return WM_HIT_RESIZE_TOP;
    if (bottom_edge) return WM_HIT_RESIZE_BOTTOM;
    if (local_y < (int32_t)state->theme.title_height) {
        /* The controls are wherever the decoration paints them -- both
         * sides ask wm_decoration_title_button_rect(), so a button cannot
         * end up drawn in one place and clicked in another. */
        wm_rect_t bar = {window->frame.x, window->frame.y, window->frame.w,
                         state->theme.title_height};
        uint32_t buttons = wm_decoration_title_button_count(window);
        if (wm_decoration_has_title_buttons(bar.w, buttons)) {
            /* In wm_title_button_t order: a dialog has the first only. */
            static const struct {
                wm_title_button_t button;
                wm_hit_zone_t zone;
            } controls[] = {
                {WM_TITLE_BUTTON_CLOSE,    WM_HIT_CLOSE},
                {WM_TITLE_BUTTON_MAXIMIZE, WM_HIT_MAXIMIZE},
                {WM_TITLE_BUTTON_MINIMIZE, WM_HIT_MINIMIZE},
            };
            for (uint32_t i = 0u; i < buttons; ++i) {
                wm_rect_t box = wm_decoration_title_button_rect(state, bar,
                                                                controls[i].button);
                if (point_in_rect(x, y, box)) return controls[i].zone;
            }
        }
        return WM_HIT_TITLE;
    }
    return WM_HIT_CONTENT;
}

wm_window_t *wm_scene_hit_test(wm_state_t *state, int32_t x, int32_t y,
                               wm_hit_zone_t *zone)
{
    if (zone) *zone = WM_HIT_NONE;
    if (!state) return NULL;
    for (int layer = (int)WM_LAYER_OVERLAY; layer >= (int)WM_LAYER_NORMAL; --layer) {
        for (wm_window_t *window = state->scene.layer_top[layer];
             window; window = window->z_next) {
            if (!window->visible || window->minimized || window->visual_alpha < 0.99f ||
                window->close_requested) continue;
            wm_rect_t frame = window->frame;
            frame.h += window->is_system ? 0u : state->theme.title_height;
            if (point_in_rect(x, y, frame)) {
                if (zone) *zone = window_zone(state, window, x, y);
                return window;
            }
        }
    }
    return NULL;
}

void wm_window_damage_content(wm_state_t *state, wm_window_t *window, wm_rect_t rect)
{
    if (!state || !window) return;
    wm_rect_t clipped = wm_rect_intersection(rect, content_bounds(window));
    if (clipped.w == 0u || clipped.h == 0u) return;
    wm_region_add(&window->damage, clipped, content_bounds(window));
    mark_content_damage_on_screen(state, window, clipped);
}

