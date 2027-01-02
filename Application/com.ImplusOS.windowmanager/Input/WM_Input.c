#include "WM_Input.h"

#include "../Compositor/WM_Compositor.h"
#include "../Compositor/WM_Damage.h"
#include "../Core/WM_Display.h"
#include "../Core/WM_Assets.h"
#include "../Core/WM_Away.h"
#include "../SceneGraph/WM_Node.h"
#include "../Animation/WM_Animation.h"
#include "../Lock/WM_Lock.h"
#include "../Core/WM_Power.h"
#include "../Shot/WM_Screenshot.h"
#include "WM_StickyKeys.h"
#include "../SceneGraph/WM_Arrange.h"
#include "../SceneGraph/WM_Workspace.h"
#include "../UI/WM_StartMenu.h"
#include "../UI/WM_Taskbar.h"
#include "../UI/WM_Desktop.h"
#include "../UI/WM_Menu.h"
#include "../UI/WM_ShellMenu.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_WifiPanel.h"
#include "../UI/WM_TrayPanel.h"
#include "../IME/WM_Ime.h"
#include "../Core/WM_Settings.h"
#include "../../../../Userland/Source/Syscalls.h"
#include "../../../../Userland/API/Source/Accounts.h"
#include "../../../../Userland/API/Source/Language.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <string.h>

#define WM_POINTER_FRAME_THROTTLE_MS 16u

static wm_rect_t screen_bounds(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static wm_rect_t expand_rect(wm_rect_t rect, int32_t amount)
{
    return (wm_rect_t){
        rect.x - amount,
        rect.y - amount,
        rect.w + (uint32_t)(amount * 2),
        rect.h + (uint32_t)(amount * 2)
    };
}

static void damage_taskbar(wm_state_t *state)
{
    wm_region_add(&state->compositor.damage,
                  expand_rect(wm_taskbar_rect(state), WM_PX(6)),
                  screen_bounds(state));
}

static void damage_start_menu(wm_state_t *state)
{
    if (!state) return;
    wm_region_add(&state->compositor.damage,
                  expand_rect(wm_start_menu_rect(state), WM_PX(8)),
                  screen_bounds(state));
}

static void damage_launcher_row(wm_state_t *state, int32_t app_index)
{
    if (app_index < 0) return;
    wm_rect_t row;
    if (wm_start_menu_app_rect(state, app_index, &row))
        wm_region_add(&state->compositor.damage, row, screen_bounds(state));
    else
        damage_start_menu(state);
}

static void damage_notification_center(wm_state_t *state)
{
    if (!state) return;
    wm_region_add(&state->compositor.damage,
                  expand_rect(wm_notification_center_rect(state), WM_PX(8)),
                  screen_bounds(state));
}

static void damage_wifi_panel(wm_state_t *state)
{
    if (!state) return;
    wm_region_add(&state->compositor.damage,
                  expand_rect(wm_wifi_panel_rect(state), WM_PX(8)),
                  screen_bounds(state));
}

static void damage_ui(wm_state_t *state)
{
    damage_taskbar(state);
    damage_start_menu(state);
    damage_notification_center(state);
    damage_wifi_panel(state);
}

static void close_wifi_panel(wm_state_t *state)
{
    state->wifi_panel.open = false;
    state->wifi_panel.selected_index = -1;
    state->wifi_panel.password_active = false;
    state->wifi_panel.password_len = 0u;
    state->wifi_panel.password[0] = '\0';
}

static void close_search(wm_state_t *state)
{
    state->launcher_open = false;
    state->search_len = 0u;
    state->search_text[0] = '\0';
    state->search_active = false;
}

static bool panel_open(const wm_state_t *state)
{
    return state->launcher_open || state->notification_center_open ||
           state->wifi_panel.open || state->tray_panel.open != WM_TRAY_PANEL_NONE;
}

static void perform_wifi_action(wm_state_t *state, wm_wifi_action_t action);

static void route_keyboard(wm_state_t *state, const ipc_message_t *message)
{
    wm_window_t *window = wm_scene_find(&state->scene, state->scene.focused_id);
    if (!window || window->owner_pid <= 0 || window->close_requested) return;

    struct {
        wm_msg_header_t header;
        input_keyboard_event_t event;
    } outgoing;
    if (message->size < sizeof(outgoing)) return;
    memcpy(&outgoing, message->data, sizeof(outgoing));
    outgoing.header.window_id = window->id;
    ipc_send_message(window->owner_pid, &outgoing, sizeof(outgoing));
}

static uint16_t clamp_u16(int32_t value)
{
    if (value < 0)      return 0u;
    if (value > 65535)  return 65535u;
    return (uint16_t)value;
}

static void route_mouse(wm_state_t *state, const input_mouse_event_t *event)
{
    wm_window_t *window = wm_scene_find(&state->scene, state->scene.focused_id);
    if (!window || window->owner_pid <= 0 || window->close_requested) return;
    struct {
        wm_msg_header_t header;
        input_mouse_event_t event;
    } outgoing;
    memset(&outgoing, 0, sizeof(outgoing));
    outgoing.header.type = WM_MOUSE_EVENT;
    outgoing.header.window_id = window->id;
    outgoing.event = *event;
    outgoing.event.x = clamp_u16((int32_t)state->scene.cursor_x - window->frame.x);
    outgoing.event.y = clamp_u16((int32_t)state->scene.cursor_y - window->frame.y -
        (int32_t)(window->is_system ? 0u : state->theme.title_height));
    ipc_send_message(window->owner_pid, &outgoing, sizeof(outgoing));
}

static bool cycle_candidate(wm_state_t *state, wm_window_t *window,
                            const wm_window_t *current_root)
{
    return wm_window_on_screen(window) && !window->close_requested &&
           window != current_root && wm_scene_parent(state, window) == NULL;
}

static void cycle_focus(wm_state_t *state)
{
    wm_window_t *current = wm_scene_find(&state->scene, state->scene.focused_id);
    wm_window_t *current_root = current ? wm_scene_group_root(state, current) : NULL;
    wm_window_t *candidate = current_root ? current_root->z_next :
        state->scene.layer_top[WM_LAYER_NORMAL];
    while (candidate && !cycle_candidate(state, candidate, current_root))
        candidate = candidate->z_next;
    if (!candidate) {
        candidate = state->scene.layer_top[WM_LAYER_NORMAL];
        while (candidate && !cycle_candidate(state, candidate, current_root))
            candidate = candidate->z_next;
    }
    if (candidate) {
        wm_scene_raise(state, candidate);
        wm_scene_focus(state, candidate);
    }
}

#define SETTINGS_APP "/Userland/com.ImplusOS.settings/com.ImplusOS.settings.elf"
#define FILES_APP    "/Userland/com.ImplusOS.filemanager/com.ImplusOS.filemanager.elf"

static void toggle_launcher(wm_state_t *state)
{
    state->launcher_open = !state->launcher_open;
    state->launcher_selected_index = -1;
    state->launcher_hover_index = -1;
    if (state->launcher_open) {
        wm_notification_close_center(state);
        wm_start_menu_clamp_scroll(state);
        state->search_active = true;
    } else {
        state->search_len = 0u;
        state->search_text[0] = '\0';
        state->search_active = false;
    }
    damage_ui(state);
}

static bool handle_zoom_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    if (!event->pressed || !state->meta_down) return false;
    switch (event->keycode) {
    case KEY_EQUAL:
    case KEY_SEMICOLON:
    case KEY_KPPLUS:
        wm_compositor_zoom(state, 1);
        return true;
    case KEY_MINUS:
    case KEY_KPMINUS:
        wm_compositor_zoom(state, -1);
        return true;
    case KEY_0:
        wm_compositor_zoom(state, 0);
        return true;
    default:
        return false;
    }
}

static bool arrange_focused(wm_state_t *state, uint16_t key)
{
    wm_window_t *window = wm_scene_find(&state->scene, state->scene.focused_id);
    if (!window || window->is_system) return false;
    switch (key) {
    case KEY_LEFT:  wm_arrange_half(state, window, WM_SIDE_LEFT); break;
    case KEY_RIGHT: wm_arrange_half(state, window, WM_SIDE_RIGHT); break;
    case KEY_DOWN:  wm_arrange_step_down(state, window); break;
    default:
        if (!window->maximized && wm_arrange_can_resize(window))
            wm_arrange_toggle_maximize(state, window);
        break;
    }
    return true;
}

static bool handle_meta_shortcut(wm_state_t *state, const input_keyboard_event_t *event)
{
    switch (event->keycode) {
    case KEY_L:
        (void)wm_lock_engage(state);
        return true;
    case KEY_E:
        (void)process_spawn(FILES_APP);
        return true;
    case KEY_I:
        (void)process_spawn(SETTINGS_APP);
        return true;
    case KEY_S:
        if ((event->modifiers & INPUT_KBD_MOD_SHIFT) == 0u) return false;
        wm_screenshot_take(state, WM_SHOT_AREA);
        return true;
    case KEY_D:
        wm_arrange_show_desktop(state);
        return true;
    case KEY_UP:
    case KEY_DOWN:
        return arrange_focused(state, event->keycode);
    case KEY_LEFT:
    case KEY_RIGHT:
        if ((event->modifiers & INPUT_KBD_MOD_CTRL) == 0u)
            return arrange_focused(state, event->keycode);
        wm_workspace_step(state, event->keycode == KEY_RIGHT ? 1 : -1,
                          (event->modifiers & INPUT_KBD_MOD_SHIFT) != 0u);
        return true;
    default:
        return false;
    }
}

static bool handle_meta_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    if (event->keycode == KEY_LEFTMETA || event->keycode == KEY_RIGHTMETA) {
        if (event->pressed) {
            if (!state->meta_down) state->meta_alone = true;
            state->meta_down = true;
        } else {
            if (state->meta_alone) toggle_launcher(state);
            state->meta_down = false;
            state->meta_alone = false;
        }
        return true;
    }
    if (!event->pressed || !state->meta_down) return false;
    state->meta_alone = false;
    return handle_zoom_key(state, event) || handle_meta_shortcut(state, event);
}

static bool handle_input_mode_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    if ((event->modifiers & INPUT_KBD_MOD_CTRL) != 0u) return false;
    const bool alt = (event->modifiers & INPUT_KBD_MOD_ALT) != 0u;
    const bool on = state->settings.ime_on;
    bool next = on;
    switch (event->keycode) {
    case KEY_GRAVE:
        if (!alt && state->settings.keyboard != KEYMAP_JIS) return false;
        next = !on;
        break;
    case KEY_KATAKANAHIRAGANA:
        next = true;
        break;
    case KEY_HENKAN:
        if (on) return false;
        next = true;
        break;
    case KEY_MUHENKAN:
        if (state->ime.preedit_count != 0u) return false;
        next = false;
        break;
    default:
        return false;
    }
    if (event->pressed && next != on) wm_settings_set_ime(state, next);
    return true;
}

static bool handle_media_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    switch (event->keycode) {
    case KEY_VOLUMEUP:
        if (event->pressed) wm_sound_change_volume(state, 1);
        return true;
    case KEY_VOLUMEDOWN:
        if (event->pressed) wm_sound_change_volume(state, -1);
        return true;
    case KEY_MUTE:
        if (event->pressed) {
            wm_settings_set_volume(state, state->settings.volume, !state->settings.muted);
            wm_settings_store(state);
        }
        return true;
    default:
        return false;
    }
}

void wm_input_handle_keyboard(wm_state_t *state, const ipc_message_t *message)
{
    if (!state || !message ||
        message->size < sizeof(wm_msg_header_t) + sizeof(input_keyboard_event_t)) return;
    const input_keyboard_event_t *event =
        (const input_keyboard_event_t *)(message->data + sizeof(wm_msg_header_t));

    state->input.modifiers = event->modifiers;
    wm_lock_input_seen(state);
    wm_power_input_seen(state);
    if (wm_power_key(state, event) || handle_media_key(state, event)) return;
    if (wm_lock_active(state)) {
        if (event->keycode == KEY_LEFTMETA || event->keycode == KEY_RIGHTMETA) {
            state->meta_down = event->pressed != 0u;
            state->meta_alone = false;
        }
        if (handle_zoom_key(state, event)) return;
        wm_lock_key(state, event);
        return;
    }
    if (wm_screenshot_key(state, event)) return;
    if (wm_menu_is_open()) {
        if (event->keycode != KEY_LEFTMETA && event->keycode != KEY_RIGHTMETA) {
            wm_menu_key(state, event);
            return;
        }
        wm_menu_close(state);
    }
    if (handle_input_mode_key(state, event) || handle_meta_key(state, event)) return;

    if (event->pressed && event->keycode == 0x0Fu && (event->modifiers & 0x04u)) {
        cycle_focus(state);
        return;
    }
    if (event->pressed && event->keycode == 0x01u &&
        (state->launcher_open || state->notification_center_open ||
         state->wifi_panel.open || state->tray_panel.open != WM_TRAY_PANEL_NONE)) {
        if (state->launcher_open && state->search_len > 0u) {
            state->search_len = 0u;
            state->search_text[0] = '\0';
            wm_scroll_reset(&state->launcher_scroll);
        } else if (state->wifi_panel.open && state->wifi_panel.selected_index >= 0) {
            state->wifi_panel.selected_index = -1;
            state->wifi_panel.password_active = false;
            state->wifi_panel.password_len = 0u;
            state->wifi_panel.password[0] = '\0';
        } else {
            state->launcher_open = false;
            state->search_len = 0u;
            state->search_text[0] = '\0';
            wm_notification_close_center(state);
            close_wifi_panel(state);
            wm_tray_panel_close(state);
        }
        damage_ui(state);
        return;
    }

    if (state->launcher_open && state->search_active && event->pressed) {
        if (event->keycode == KEY_BACKSPACE) {
            if (wm_start_menu_input_backspace(state)) damage_ui(state);
            return;
        }
        if (event->keycode == KEY_UP || event->keycode == KEY_DOWN) {
            if (wm_start_menu_move_selection(state,
                    event->keycode == KEY_DOWN ? 1 : -1)) {
                damage_start_menu(state);
            }
            return;
        }
        if (event->keycode == KEY_PAGEUP || event->keycode == KEY_PAGEDOWN) {

            (void)wm_start_menu_scroll_page(state,
                event->keycode == KEY_PAGEDOWN ? 1 : -1);
            return;
        }
        if (event->keycode == KEY_ENTER) {
            if (wm_start_menu_launch_selected(state) >= 0) {
                state->launcher_open = false;
                state->search_len = 0u;
                state->search_text[0] = '\0';
                state->launcher_selected_index = -1;
                damage_ui(state);
            }
            return;
        }
        if (event->ascii >= 0x20 && event->ascii < 0x7F) {
            if (wm_start_menu_input_char(state, (char)event->ascii)) {
                state->launcher_hover_index = -1;
                damage_ui(state);
            }
            return;
        }
    }
    if (state->wifi_panel.open && state->wifi_panel.password_active && event->pressed) {
        if (event->keycode == 0x0Eu) {
            if (wm_wifi_panel_input_backspace(state)) damage_wifi_panel(state);
            return;
        }
        if (event->keycode == 0x1Cu) {
            perform_wifi_action(state, (wm_wifi_action_t){
                WM_WIFI_ACTION_CONNECT_PSK, (uint32_t)state->wifi_panel.selected_index});
            return;
        }
        if (event->ascii >= 0x20 && event->ascii < 0x7F) {
            if (wm_wifi_panel_input_char(state, (char)event->ascii))
                damage_wifi_panel(state);
            return;
        }
    }
    if (wm_ime_filter_key(state, event)) return;
    if (state->scene.focused_id != 0u) route_keyboard(state, message);
    else if (!panel_open(state)) (void)wm_desktop_key(state, event);
}

static void update_resize_cursor(wm_state_t *state, wm_hit_zone_t zone)
{
    wm_cursor_style_t style = WM_CURSOR_DEFAULT;
    if (zone == WM_HIT_RESIZE_LEFT || zone == WM_HIT_RESIZE_RIGHT)
        style = WM_CURSOR_RESIZE_HORIZONTAL;
    else if (zone == WM_HIT_RESIZE_TOP || zone == WM_HIT_RESIZE_BOTTOM)
        style = WM_CURSOR_RESIZE_VERTICAL;
    else if (zone == WM_HIT_RESIZE_TOP_LEFT || zone == WM_HIT_RESIZE_BOTTOM_RIGHT)
        style = WM_CURSOR_RESIZE_DIAGONAL_NW_SE;
    else if (zone == WM_HIT_RESIZE_TOP_RIGHT || zone == WM_HIT_RESIZE_BOTTOM_LEFT)
        style = WM_CURSOR_RESIZE_DIAGONAL_NE_SW;
    state->scene.cursor_style = style;
}

static void update_hover(wm_state_t *state)
{
    wm_hit_zone_t zone = WM_HIT_NONE;
    wm_window_t *hit = wm_scene_hit_test(state,
        (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y, &zone);

    if (hit && wm_scene_input_target(state, hit) != hit) zone = WM_HIT_CONTENT;
    uint32_t hit_id = hit ? hit->id : 0u;
    bool launcher_active = state->launcher_open;
    if (state->input.last_hover_window_id == hit_id &&
        state->input.last_hover_zone == zone &&
        !launcher_active) {
        if (!state->input.resizing) update_resize_cursor(state, zone);
        return;
    }
    state->input.last_hover_window_id = hit_id;
    state->input.last_hover_zone = zone;
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        wm_window_t *window = state->scene.id_table[id];
        if (!window) continue;
        bool close    = window == hit && zone == WM_HIT_CLOSE;
        bool maximize = window == hit && zone == WM_HIT_MAXIMIZE;
        bool minimize = window == hit && zone == WM_HIT_MINIMIZE;
        if (window->hover_close    != close    ||
            window->hover_maximize != maximize ||
            window->hover_minimize != minimize) {
            window->hover_close    = close;
            window->hover_maximize = maximize;
            window->hover_minimize = minimize;
            wm_window_mark_visual_damage(state, window);
        }
    }
    if (!state->input.resizing) update_resize_cursor(state, zone);

    int32_t old_hover = state->launcher_hover_index;
    state->launcher_hover_index = -1;
    if (state->launcher_open) {
        wm_launcher_action_t action = wm_start_menu_hit_test(state,
            (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
        if (action.kind == WM_LAUNCHER_ACTION_APP)
            state->launcher_hover_index = (int32_t)action.app_index;
    }
    int32_t new_hover = state->launcher_hover_index;
    if (old_hover != new_hover) {
        damage_launcher_row(state, old_hover);
        damage_launcher_row(state, new_hover);

        if ((old_hover < 0) != (new_hover < 0))
            damage_launcher_row(state, state->launcher_selected_index);
    }
}

static void update_taskbar_hover(wm_state_t *state)
{
    wm_taskbar_hit_t hit = wm_taskbar_hit_test(state,
        (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
    if (state->taskbar_hover_kind != (uint32_t)hit.kind ||
        state->taskbar_hover_window_id != hit.window_id) {
        state->taskbar_hover_kind = (uint32_t)hit.kind;
        state->taskbar_hover_window_id = hit.window_id;
        damage_taskbar(state);
    }
}

static void begin_pointer_action(wm_state_t *state, wm_window_t *window,
                                 wm_hit_zone_t zone)
{
    state->input.active_window_id = window->id;
    state->input.pointer_start_x  = (int32_t)state->scene.cursor_x;
    state->input.pointer_start_y  = (int32_t)state->scene.cursor_y;
    state->input.frame_start      = window->frame;
    if (zone >= WM_HIT_RESIZE_LEFT) {
        state->input.resizing    = true;
        state->input.resize_zone = zone;
        update_resize_cursor(state, zone);
    } else if (zone == WM_HIT_TITLE && !window->maximized) {
        state->input.dragging = true;
    }
}

static void update_drag(wm_state_t *state)
{
    wm_window_t *window = wm_scene_find(&state->scene, state->input.active_window_id);
    if (!window) return;
    int32_t dx = (int32_t)state->scene.cursor_x - state->input.pointer_start_x;
    int32_t dy = (int32_t)state->scene.cursor_y - state->input.pointer_start_y;
    wm_rect_t frame = state->input.frame_start;
    frame.x += dx;
    frame.y += dy;
    wm_rect_t bounds = wm_display_virtual_bounds(state);
    int32_t min_y = bounds.y + 4;
    if (min_y < 4) min_y = 4;
    if (frame.y < min_y) frame.y = min_y;
#if !WM_TASKBAR_AT_TOP
    int32_t max_y = bounds.y + (int32_t)bounds.h -
        (int32_t)state->theme.title_height - 4;
    if (frame.y > max_y) frame.y = max_y;
#endif
    int32_t right_limit = bounds.x + (int32_t)bounds.w - 48;
    if (frame.x > right_limit) frame.x = right_limit;
    if (frame.x + (int32_t)frame.w < bounds.x + 48)
        frame.x = bounds.x + 48 - (int32_t)frame.w;
    wm_scene_set_frame(state, window, frame);
}

static void update_resize(wm_state_t *state)
{
    wm_window_t *window = wm_scene_find(&state->scene, state->input.active_window_id);
    if (!window) return;
    int32_t dx = (int32_t)state->scene.cursor_x - state->input.pointer_start_x;
    int32_t dy = (int32_t)state->scene.cursor_y - state->input.pointer_start_y;
    wm_rect_t frame = state->input.frame_start;
    int32_t right  = frame.x + (int32_t)frame.w;
    int32_t bottom = frame.y + (int32_t)state->theme.title_height + (int32_t)frame.h;
    wm_hit_zone_t zone = state->input.resize_zone;
    bool left        = zone==WM_HIT_RESIZE_LEFT||zone==WM_HIT_RESIZE_TOP_LEFT||zone==WM_HIT_RESIZE_BOTTOM_LEFT;
    bool right_edge  = zone==WM_HIT_RESIZE_RIGHT||zone==WM_HIT_RESIZE_TOP_RIGHT||zone==WM_HIT_RESIZE_BOTTOM_RIGHT;
    bool top         = zone==WM_HIT_RESIZE_TOP||zone==WM_HIT_RESIZE_TOP_LEFT||zone==WM_HIT_RESIZE_TOP_RIGHT;
    bool bottom_edge = zone==WM_HIT_RESIZE_BOTTOM||zone==WM_HIT_RESIZE_BOTTOM_LEFT||zone==WM_HIT_RESIZE_BOTTOM_RIGHT;
    if (left) {
        int32_t new_x = frame.x + dx;
        int32_t new_w = right - new_x;
        if (new_w >= (int32_t)WM_MIN_WINDOW_WIDTH) { frame.x = new_x; frame.w = (uint32_t)new_w; }
    }
    if (right_edge) {
        int32_t new_w = (int32_t)frame.w + dx;
        if (new_w >= (int32_t)WM_MIN_WINDOW_WIDTH) frame.w = (uint32_t)new_w;
    }
    if (top) {
        int32_t new_y = frame.y + dy;
        int32_t new_h = bottom - new_y - (int32_t)state->theme.title_height;
        if (new_h >= (int32_t)WM_MIN_WINDOW_HEIGHT) { frame.y = new_y; frame.h = (uint32_t)new_h; }
    }
    if (bottom_edge) {
        int32_t new_h = (int32_t)frame.h + dy;
        if (new_h >= (int32_t)WM_MIN_WINDOW_HEIGHT) frame.h = (uint32_t)new_h;
    }
    wm_scene_set_frame(state, window, frame);
}

static bool handle_taskbar_click(wm_state_t *state)
{
    wm_taskbar_hit_t hit = wm_taskbar_hit_test(state,
        (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
    if (hit.kind == WM_TASKBAR_HIT_NONE) return false;
    if (hit.kind != WM_TASKBAR_HIT_AUDIO && hit.kind != WM_TASKBAR_HIT_IME) {
        wm_tray_panel_close(state);
    }
    if (hit.kind == WM_TASKBAR_HIT_LAUNCHER) {
        toggle_launcher(state);
    } else if (hit.kind == WM_TASKBAR_HIT_NOTIFICATION ||
               hit.kind == WM_TASKBAR_HIT_CLOCK) {
        state->launcher_open = false;
        state->search_len = 0u;
        state->search_text[0] = '\0';
        close_wifi_panel(state);
        wm_notification_toggle_center(state);
        damage_ui(state);
    } else if (hit.kind == WM_TASKBAR_HIT_NETWORK) {
        state->launcher_open = false;
        state->search_len = 0u;
        state->search_text[0] = '\0';
        wm_notification_close_center(state);
        bool opening = !state->wifi_panel.open;
        close_wifi_panel(state);
        state->wifi_panel.open = opening;
        if (opening) {

            state->wifi_panel.last_status_poll_ms = 0u;
            state->wifi_panel.last_results_poll_ms = 0u;
            perform_wifi_action(state, (wm_wifi_action_t){WM_WIFI_ACTION_SCAN, 0u});
        }
        damage_ui(state);
    } else if (hit.kind == WM_TASKBAR_HIT_AUDIO ||
               hit.kind == WM_TASKBAR_HIT_IME) {

        close_search(state);
        wm_notification_close_center(state);
        close_wifi_panel(state);
        wm_tray_panel_toggle(state, hit.kind == WM_TASKBAR_HIT_AUDIO
                                        ? WM_TRAY_PANEL_SOUND
                                        : WM_TRAY_PANEL_INPUT);
        damage_ui(state);
    } else if (hit.kind == WM_TASKBAR_HIT_WORKSPACE) {
        wm_workspace_switch(state, hit.index);
    } else if (hit.kind == WM_TASKBAR_HIT_WINDOW) {
        wm_window_t *window = wm_scene_find(&state->scene, hit.window_id);
        if (!window) return true;
        if (window->minimized || !window->visible) {
            wm_scene_restore(state, window);
        } else if (wm_scene_group_has_focus(state, window)) {
            wm_scene_minimize(state, window);
        } else {
            wm_scene_raise(state, window);
            wm_scene_focus(state, window);
        }
        damage_ui(state);
    }
    return true;
}

static bool handle_notification_center_click(wm_state_t *state)
{
    if (!state->notification_center_open) return false;
    if (wm_notification_center_contains(state,
            (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y))
        return true;
    wm_notification_close_center(state);
    damage_ui(state);
    return false;
}

static void perform_wifi_action(wm_state_t *state, wm_wifi_action_t action)
{
    wm_wifi_panel_t *p = &state->wifi_panel;
    switch (action.kind) {
        case WM_WIFI_ACTION_SCAN:
            if (wifi_scan_start()) {
                extern uint64_t get_uptime_ms(void);
                p->scan_active = true;
                p->scan_started_ms = get_uptime_ms();
                p->result_count = 0u;
                wm_scroll_reset(&p->scroll);
            }
            damage_wifi_panel(state);
            break;
        case WM_WIFI_ACTION_CONNECT_OPEN:
            if (action.index < p->result_count) {
                (void)wifi_connect(p->results[action.index].ssid, NULL);
                p->last_status_poll_ms = 0u;
            }
            damage_wifi_panel(state);
            break;
        case WM_WIFI_ACTION_SELECT:
            if (action.index < p->result_count) {
                p->selected_index = (int32_t)action.index;
                p->password_active = true;
                p->password_len = 0u;
                p->password[0] = '\0';
            }
            damage_wifi_panel(state);
            break;
        case WM_WIFI_ACTION_CONNECT_PSK:
            if (p->selected_index >= 0 && (uint32_t)p->selected_index < p->result_count &&
                p->password_len >= 8u) {
                (void)wifi_connect(p->results[p->selected_index].ssid, p->password);
                p->last_status_poll_ms = 0u;
                p->selected_index = -1;
                p->password_active = false;
                p->password_len = 0u;
                p->password[0] = '\0';
            }
            damage_wifi_panel(state);
            break;
        case WM_WIFI_ACTION_BACK:
            p->selected_index = -1;
            p->password_active = false;
            p->password_len = 0u;
            p->password[0] = '\0';
            damage_wifi_panel(state);
            break;
        case WM_WIFI_ACTION_DISCONNECT:
            wifi_disconnect();
            p->last_status_poll_ms = 0u;
            damage_wifi_panel(state);
            break;
        case WM_WIFI_ACTION_NONE:
        default:
            break;
    }
}

static bool handle_wifi_panel_click(wm_state_t *state)
{
    if (!state->wifi_panel.open) return false;
    wm_wifi_action_t action = wm_wifi_panel_hit_test(state,
        (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
    if (action.kind != WM_WIFI_ACTION_NONE) {
        perform_wifi_action(state, action);
        return true;
    }
    if (!wm_wifi_panel_contains(state,
            (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y)) {
        close_wifi_panel(state);
        damage_ui(state);
    }
    return false;
}

static bool handle_tray_panel_click(wm_state_t *state)
{
    if (state->tray_panel.open == WM_TRAY_PANEL_NONE) return false;
    if (wm_tray_panel_press(state, (int32_t)state->scene.cursor_x,
                            (int32_t)state->scene.cursor_y)) return true;
    wm_tray_panel_close(state);
    return false;
}

static bool may_shut_down(wm_state_t *state)
{
    if (state->away.shutdown_warned || accounts_signed_in() <= 1u) return true;
    state->away.shutdown_warned = true;
    wm_notification_add(state, TR("ほかの人がサインインしたままです"),
                        TR("もう一度選ぶと、その人のアプリも終了します。"));
    return false;
}

static bool handle_launcher_click(wm_state_t *state)
{
    if (!state->launcher_open) return false;
    wm_launcher_action_t action = wm_start_menu_hit_test(state,
        (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
    if (action.kind == WM_LAUNCHER_ACTION_APP &&
        action.app_index < state->assets.app_count) {
        (void)wm_assets_launch(&state->assets.apps[action.app_index]);
        state->launcher_open = false;
        state->search_len = 0u;
        state->search_text[0] = '\0';
        damage_ui(state);
        return true;
    }
    if (action.kind == WM_LAUNCHER_ACTION_REBOOT) {
        if (may_shut_down(state)) system_reboot();
        return true;
    }
    if (action.kind == WM_LAUNCHER_ACTION_SHUTDOWN) {
        if (may_shut_down(state)) system_shutdown();
        return true;
    }
    if (action.kind == WM_LAUNCHER_ACTION_SWITCH_USER) {
        damage_ui(state);
        wm_away_switch_user(state);
        return true;
    }
    if (action.kind == WM_LAUNCHER_ACTION_SIGN_OUT) { state->running = false; return true; }
    if (action.kind == WM_LAUNCHER_ACTION_SLEEP) {
        state->launcher_open = false;
        damage_ui(state);
        wm_power_suspend(state);
        return true;
    }
    if (action.kind == WM_LAUNCHER_ACTION_LOCK) {
        damage_ui(state);
        (void)wm_lock_engage(state);
        return true;
    }
    wm_rect_t menu = wm_start_menu_rect(state);
    if (!wm_rect_intersects((wm_rect_t){(int32_t)state->scene.cursor_x,
                                         (int32_t)state->scene.cursor_y, 1u, 1u}, menu)) {
        state->launcher_open = false;
        state->search_len = 0u;
        state->search_text[0] = '\0';
        damage_ui(state);
    }
    return true;
}

static void send_pointer(const wm_window_t *window, uint8_t buttons)
{
    struct {
        wm_msg_header_t header;
        input_mouse_event_t event;
    } outgoing;
    memset(&outgoing, 0, sizeof(outgoing));
    outgoing.header.type = WM_MOUSE_EVENT;
    outgoing.header.window_id = window->id;
    outgoing.event.buttons = buttons;
    outgoing.event.x = UINT16_MAX;
    outgoing.event.y = UINT16_MAX;
    ipc_send_message(window->owner_pid, &outgoing, sizeof(outgoing));
}

static void leave_window(wm_state_t *state)
{
    const wm_window_t *window = wm_scene_find(&state->scene, state->scene.focused_id);
    if (!window) return;
    wm_ime_finish(state);
    if (window->owner_pid > 0 && !window->close_requested) {
        send_pointer(window, 1u);
        send_pointer(window, 0u);
    }
    wm_scene_drop_focus(state);
}

static bool over_desktop(wm_state_t *state)
{
    const int32_t x = (int32_t)state->scene.cursor_x, y = (int32_t)state->scene.cursor_y;
    wm_hit_zone_t zone = WM_HIT_NONE;
    return y < wm_taskbar_rect(state).y && !panel_open(state) &&
           wm_scene_hit_test(state, x, y, &zone) == NULL;
}

static void close_panels(wm_state_t *state)
{
    close_search(state);
    wm_notification_close_center(state);
    close_wifi_panel(state);
    wm_tray_panel_close(state);
    damage_ui(state);
}

static bool handle_right_press(wm_state_t *state)
{
    const int32_t x = (int32_t)state->scene.cursor_x, y = (int32_t)state->scene.cursor_y;
    state->input.menu_x = x;
    state->input.menu_y = y;
    if (y >= wm_taskbar_rect(state).y) {
        const wm_taskbar_hit_t hit = wm_taskbar_hit_test(state, x, y);
        const wm_window_t *owner = hit.kind == WM_TASKBAR_HIT_WINDOW
                                       ? wm_scene_find(&state->scene, hit.window_id) : NULL;
        close_panels(state);
        if (owner) wm_shell_menu_window(state, owner, x, y);
        else wm_shell_menu_taskbar(state, x, y);
        return true;
    }
    if (state->launcher_open) {
        const wm_launcher_action_t action = wm_start_menu_hit_test(state, x, y);
        if (action.kind == WM_LAUNCHER_ACTION_APP &&
            action.app_index < state->assets.app_count) {
            wm_shell_menu_app(state, action.app_index, x, y);
            return true;
        }
    }
    if (panel_open(state)) return true;

    wm_hit_zone_t zone = WM_HIT_NONE;
    wm_window_t *window = wm_scene_hit_test(state, x, y, &zone);
    if (!window) {
        leave_window(state);
        wm_desktop_open_menu(state, x, y);
        return true;
    }
    wm_desktop_leave(state);
    wm_window_t *target = wm_scene_input_target(state, window);
    if (state->scene.focused_id != target->id) {
        wm_scene_raise(state, target);
        wm_scene_focus(state, target);
    }
    if (target != window) return true;
    if (zone != WM_HIT_TITLE) return zone != WM_HIT_CONTENT;
    wm_shell_menu_window(state, window, x, y);
    return true;
}

static bool pointer_in_menu(wm_state_t *state, int32_t x, int32_t y, bool left_down,
                            bool right_down, bool left_up, bool right_up)
{
    if (!wm_menu_is_open()) return false;
    state->scene.cursor_style = WM_CURSOR_DEFAULT;
    wm_menu_hover(state, x, y);
    if ((left_down || right_down) && !wm_menu_contains(x, y)) {
        wm_menu_close(state);
        return !right_down;
    }
    const int32_t dx = x - state->input.menu_x, dy = y - state->input.menu_y;
    const bool moved = dx * dx + dy * dy > WM_PX(6) * WM_PX(6);
    if (left_up || (right_up && moved)) wm_menu_release(state, x, y);
    return true;
}

static bool pointer_on_desktop(wm_state_t *state, int32_t x, int32_t y, bool held)
{
    if (!wm_desktop_grabbed()) return false;
    if (held) wm_desktop_drag(state, x, y);
    else wm_desktop_release(state, x, y, over_desktop(state));
    return true;
}

static bool handle_window_click(wm_state_t *state, uint64_t now_ms)
{
    wm_hit_zone_t zone = WM_HIT_NONE;
    wm_window_t *window = wm_scene_hit_test(state,
        (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y, &zone);
    if (!window) {
        leave_window(state);
        wm_desktop_press(state, (int32_t)state->scene.cursor_x,
                         (int32_t)state->scene.cursor_y, now_ms);
        return true;
    }
    wm_desktop_leave(state);

    wm_window_t *dialog = wm_scene_input_target(state, window);
    if (dialog != window) {
        wm_scene_raise(state, dialog);
        wm_scene_focus(state, dialog);
        state->input.last_title_click_window = 0u;
        return true;
    }
    wm_scene_raise(state, window);
    wm_scene_focus(state, window);
    if (zone == WM_HIT_CLOSE)    { wm_scene_destroy_window(state, window->id); return false; }
    if (zone == WM_HIT_MAXIMIZE) { wm_arrange_toggle_maximize(state, window); return false; }
    if (zone == WM_HIT_MINIMIZE) { wm_scene_minimize(state, window); return false; }

    if (zone == WM_HIT_TITLE && window->parent_id == 0u &&
        state->input.last_title_click_window == window->id &&
        now_ms - state->input.last_title_click_ms <= 350u) {
        wm_arrange_toggle_maximize(state, window);
        state->input.last_title_click_window = 0u;
        state->input.last_title_click_ms     = 0u;
        return false;
    }
    if (zone == WM_HIT_TITLE) {
        state->input.last_title_click_window = window->id;
        state->input.last_title_click_ms     = now_ms;
    }
    begin_pointer_action(state, window, zone);
    return false;
}

static void handle_mouse_event(wm_state_t *state,
                               const input_mouse_event_t *event,
                               bool absolute_position,
                               uint32_t absolute_x,
                               uint32_t absolute_y,
                               uint64_t sequence)
{
    if (!state || !event) return;
    if (sequence != 0u &&
        sequence <= state->input.last_kernel_pointer_sequence) {
        return;
    }

    int32_t x;
    int32_t y;
    if (absolute_position) {
        x = (int32_t)absolute_x;
        y = (int32_t)absolute_y;
    } else {
        int16_t delta_x = (int16_t)event->x;
        int16_t delta_y = (int16_t)event->y;
        x = (int32_t)state->scene.cursor_x + delta_x;
        y = (int32_t)state->scene.cursor_y + delta_y;
    }
    if (x < 0) x = 0;
    if (y < 0) y = 0;
    if (x >= (int32_t)state->compositor.framebuffer_width)
        x = (int32_t)state->compositor.framebuffer_width - 1;
    if (y >= (int32_t)state->compositor.framebuffer_height)
        y = (int32_t)state->compositor.framebuffer_height - 1;
    uint32_t old_x = state->scene.cursor_x;
    uint32_t old_y = state->scene.cursor_y;
    bool old_visible = state->scene.cursor_visible;
    state->scene.cursor_x = (uint32_t)x;
    state->scene.cursor_y = (uint32_t)y;
    state->scene.cursor_visible = true;
    if (!old_visible || old_x != state->scene.cursor_x ||
        old_y != state->scene.cursor_y) {
        state->compositor.next_frame_ms = 0u;

        state->launcher_selected_index = -1;
    }
    if (sequence != 0u) {
        state->input.last_kernel_pointer_sequence = sequence;
    }

    uint8_t buttons  = event->buttons;
    uint8_t previous = state->input.previous_buttons;
    bool left_down   = (buttons & 1u) != 0u && (previous & 1u) == 0u;
    bool left_held   = (buttons & 1u) != 0u;
    bool left_up     = (buttons & 1u) == 0u && (previous & 1u) != 0u;
    bool right_down  = (buttons & 2u) != 0u && (previous & 2u) == 0u;
    bool right_up    = (buttons & 2u) == 0u && (previous & 2u) != 0u;
    state->input.previous_buttons = buttons;
    if (buttons == 0u && previous != 0u) state->input.sticky_click = true;

    wm_lock_input_seen(state);
    wm_power_input_seen(state);
    if (wm_lock_active(state)) {
        state->scene.cursor_style = WM_CURSOR_DEFAULT;
        if (left_down) wm_lock_press(state, x, y);
        return;
    }
    if (wm_screenshot_selecting()) {
        state->scene.cursor_style = WM_CURSOR_DEFAULT;
        wm_screenshot_pointer(state, x, y, left_down, left_up);
        return;
    }

    if (pointer_in_menu(state, x, y, left_down, right_down, left_up, right_up)) return;
    if (pointer_on_desktop(state, x, y, left_held)) return;

    if (state->input.dragging && left_held) {
        extern uint64_t get_uptime_ms(void);
        uint64_t now_ms = get_uptime_ms();
        if (now_ms - state->input.last_pointer_frame_ms >= WM_POINTER_FRAME_THROTTLE_MS) {
            state->input.last_pointer_frame_ms = now_ms;
            update_drag(state);
        }
        route_mouse(state, event);
        return;
    }
    if (state->input.resizing && left_held) {
        extern uint64_t get_uptime_ms(void);
        uint64_t now_ms = get_uptime_ms();
        if (now_ms - state->input.last_pointer_frame_ms >= WM_POINTER_FRAME_THROTTLE_MS) {
            state->input.last_pointer_frame_ms = now_ms;
            update_resize(state);
        }
        route_mouse(state, event);
        return;
    }

    update_taskbar_hover(state);
    update_hover(state);
    wm_desktop_hover(state, x, y, over_desktop(state));

    if (event->wheel != 0) {
        int32_t delta_px = -(int32_t)event->wheel * WM_SCROLL_WHEEL_PX;
        if (state->launcher_open)
            (void)wm_start_menu_scroll(state, delta_px);
        else if (state->notification_center_open)
            (void)wm_notification_center_scroll(state, delta_px);
        else if (state->wifi_panel.open)
            (void)wm_wifi_panel_scroll(state, delta_px);
        else if (state->tray_panel.open == WM_TRAY_PANEL_SOUND ||
                 state->taskbar_hover_kind == WM_TASKBAR_HIT_AUDIO)
            wm_sound_change_volume(state, event->wheel);
    }
    wm_tray_panel_drag(state, x);
    if (left_up) {
        wm_tray_panel_release(state);
        wm_window_t *window = wm_scene_find(&state->scene, state->input.active_window_id);
        if (state->input.dragging && window) wm_arrange_after_drag(state, window);
        state->input.dragging        = false;
        state->input.resizing        = false;
        state->input.active_window_id = 0u;
        state->scene.cursor_style    = WM_CURSOR_DEFAULT;
    }
    bool consumed = false;
    if (left_down) {
        extern uint64_t get_uptime_ms(void);
        state->input.last_pointer_frame_ms = get_uptime_ms();
        if (handle_taskbar_click(state)) {
            consumed = true;
        } else if (handle_notification_center_click(state)) {
            consumed = true;
        } else if (handle_wifi_panel_click(state)) {
            consumed = true;
        } else if (handle_tray_panel_click(state)) {
            consumed = true;
        } else if (handle_launcher_click(state)) {
            consumed = true;
        } else {
            consumed = handle_window_click(state, get_uptime_ms());
        }
    }
    if (right_down && !left_held) consumed = handle_right_press(state);
    if (!consumed && !panel_open(state))
        route_mouse(state, event);
}

static int32_t clamp_delta(int32_t value)
{
    if (value > 32767)  return 32767;
    if (value < -32768) return -32768;
    return value;
}

bool wm_input_poll_raw_mouse(wm_state_t *state)
{
    if (!state) return false;

    input_mouse_event_t raw;
    input_mouse_event_t accum;
    memset(&accum, 0, sizeof(accum));
    int32_t dx = 0;
    int32_t dy = 0;
    uint32_t count = 0u;
    bool have_abs = false;
    int32_t abs_x = 0;
    int32_t abs_y = 0;
    int32_t wheel = 0;
    while (input_read_mouse(&raw) > 0) {
        if ((raw.flags & INPUT_MOUSE_FLAG_ABSOLUTE) != 0u) {

            uint32_t w = state->compositor.framebuffer_width;
            uint32_t h = state->compositor.framebuffer_height;
            abs_x = (int32_t)(((uint64_t)raw.x * (w > 0u ? w - 1u : 0u)) /
                              INPUT_MOUSE_ABS_MAX);
            abs_y = (int32_t)(((uint64_t)raw.y * (h > 0u ? h - 1u : 0u)) /
                              INPUT_MOUSE_ABS_MAX);
            have_abs = true;
            dx = 0;
            dy = 0;
        } else {
            dx += (int16_t)raw.x;
            dy += (int16_t)raw.y;
        }
        accum.buttons = raw.buttons;

        wheel += raw.wheel;
        ++count;
    }
    if (count == 0u) return false;
    accum.wheel = (int8_t)(wheel > 127 ? 127 : (wheel < -127 ? -127 : wheel));

    if (have_abs) {
        int32_t x = abs_x + dx;
        int32_t y = abs_y + dy;
        handle_mouse_event(state, &accum, true,
                           (uint32_t)(x < 0 ? 0 : x),
                           (uint32_t)(y < 0 ? 0 : y), 0u);
        return true;
    }
    accum.x = (uint16_t)(int16_t)clamp_delta(dx);
    accum.y = (uint16_t)(int16_t)clamp_delta(dy);
    handle_mouse_event(state, &accum, false, 0u, 0u, 0u);
    return true;
}

static void key_arrived(wm_state_t *state, const input_keyboard_event_t *event)
{
    struct {
        wm_msg_header_t header;
        input_keyboard_event_t event;
    } payload;
    memset(&payload, 0, sizeof(payload));
    payload.header.type = WM_KEYBOARD_EVENT;
    payload.event = *event;

    ipc_message_t message;
    message.sender_pid = -1;
    message.size = (uint32_t)sizeof(payload);
    memcpy(message.data, &payload, sizeof(payload));

    wm_input_handle_keyboard(state, &message);
}

bool wm_input_poll_raw_keyboard(wm_state_t *state)
{
    if (!state) return false;

    bool consumed_any = false;
    if (state->input.sticky_click) {
        state->input.sticky_click = false;
        wm_sticky_keys_clicked(state, key_arrived);
    }
    input_keyboard_event_t event;
    while (input_read_keyboard(&event) > 0) {
        consumed_any = true;
        wm_sticky_keys_filter(state, &event, key_arrived);
    }
    return consumed_any;
}
