#include "WM_ShellMenu.h"

#include "WM_Desktop.h"
#include "WM_DesktopItems.h"
#include "WM_Menu.h"
#include "../Compositor/WM_Compositor.h"
#include "../Core/WM_Assets.h"
#include "../SceneGraph/WM_Arrange.h"
#include "../SceneGraph/WM_Node.h"
#include "../SceneGraph/WM_Workspace.h"
#include "../../../../Userland/API/Source/Language.h"
#include "../../../../Userland/API/Source/Process.h"

#define TASKS_APP    "/Userland/com.ImplusOS.taskmanager/com.ImplusOS.taskmanager.ELF"
#define SETTINGS_APP "/Userland/com.ImplusOS.settings/com.ImplusOS.settings.ELF"

typedef enum {
    CMD_MINIMIZE = 1, CMD_RESTORE, CMD_MAXIMIZE, CMD_LEFT, CMD_RIGHT, CMD_TO_PREVIOUS,
    CMD_TO_NEXT, CMD_CLOSE, CMD_SHOW_DESKTOP, CMD_TASKS, CMD_SETTINGS, CMD_OPEN, CMD_PIN,
} command_t;

static void run_window(wm_state_t *state, uint32_t command, uint32_t id)
{
    wm_window_t *window = wm_scene_find(&state->scene, id);
    if (!window) return;
    const uint32_t workspace = state->scene.workspace;
    switch ((command_t)command) {
    case CMD_MINIMIZE:    wm_scene_minimize(state, window); break;
    case CMD_RESTORE:     wm_scene_restore(state, window); break;
    case CMD_MAXIMIZE:    wm_arrange_toggle_maximize(state, window); break;
    case CMD_LEFT:        wm_arrange_half(state, window, WM_SIDE_LEFT); break;
    case CMD_RIGHT:       wm_arrange_half(state, window, WM_SIDE_RIGHT); break;
    case CMD_TO_PREVIOUS: wm_workspace_place(state, window, workspace - 1u); break;
    case CMD_TO_NEXT:     wm_workspace_place(state, window, workspace + 1u); break;
    case CMD_CLOSE:       wm_scene_destroy_window(state, id); break;
    default:              break;
    }
}

void wm_shell_menu_window(wm_state_t *state, const wm_window_t *window, int32_t x, int32_t y)
{
    wm_menu_item_t items[WM_MENU_ITEMS_MAX];
    uint32_t n = 0u;
    const bool fixed = !wm_arrange_can_resize(window);
    const bool gone = window->minimized;
    const uint32_t workspace = state->scene.workspace;
    if (gone) {
        items[n++] = (wm_menu_item_t){TR("元に戻す"), WM_ICON_RESTORE, CMD_RESTORE, false, false, false};
    } else {
        items[n++] = (wm_menu_item_t){TR("最小化"), WM_ICON_MINIMIZE, CMD_MINIMIZE, window->parent_id != 0u, false, false};
        items[n++] = (wm_menu_item_t){window->maximized ? TR("元のサイズに戻す") : TR("最大化"),
                                      window->maximized ? WM_ICON_RESTORE : WM_ICON_MAXIMIZE,
                                      CMD_MAXIMIZE, fixed, false, false};
        items[n++] = (wm_menu_item_t){TR("左半分に並べる"), WM_ICON_ARROW_BACK, CMD_LEFT, fixed, false, true};
        items[n++] = (wm_menu_item_t){TR("右半分に並べる"), WM_ICON_FORWARD, CMD_RIGHT, fixed, false, false};
    }
    items[n++] = (wm_menu_item_t){TR("前のワークスペースへ移動"), WM_MENU_NO_ICON, CMD_TO_PREVIOUS,
                                  workspace == 0u, false, true};
    items[n++] = (wm_menu_item_t){TR("次のワークスペースへ移動"), WM_MENU_NO_ICON, CMD_TO_NEXT,
                                  workspace + 1u == WM_WORKSPACE_COUNT, false, false};
    items[n++] = (wm_menu_item_t){TR("閉じる"), WM_ICON_CLOSE, CMD_CLOSE, false, false, true};
    wm_menu_open(state, x, y, items, n, run_window, window->id);
}

static void run_taskbar(wm_state_t *state, uint32_t command, uint32_t subject)
{
    (void)subject;
    switch ((command_t)command) {
    case CMD_SHOW_DESKTOP: wm_arrange_show_desktop(state); break;
    case CMD_TASKS:        (void)process_spawn(TASKS_APP); break;
    case CMD_SETTINGS:     (void)process_spawn(SETTINGS_APP); break;
    default:               break;
    }
}

void wm_shell_menu_taskbar(wm_state_t *state, int32_t x, int32_t y)
{
    const wm_menu_item_t items[] = {
        {TR("デスクトップを表示"), WM_ICON_SCREEN, CMD_SHOW_DESKTOP, false, false, false},
        {TR("タスク マネージャー"), WM_ICON_MEMORY, CMD_TASKS, false, false, true},
        {TR("設定"), WM_ICON_SETTINGS, CMD_SETTINGS, false, false, false},
    };
    wm_menu_open(state, x, y, items, sizeof(items) / sizeof(items[0]), run_taskbar, 0u);
}

static void run_app(wm_state_t *state, uint32_t command, uint32_t index)
{
    if (index >= state->assets.app_count) return;
    const wm_launcher_app_t *app = &state->assets.apps[index];
    if (command == CMD_PIN) {
        wm_desktop_toggle_app(state, app);
        return;
    }
    (void)wm_assets_launch(app);
    state->launcher_open = false;
    state->search_len = 0u;
    state->search_text[0] = '\0';
    state->search_active = false;
    wm_compositor_damage_all(state);
}

void wm_shell_menu_app(wm_state_t *state, uint32_t app_index, int32_t x, int32_t y)
{
    const bool pinned = wm_desktop_has_app(&state->assets.apps[app_index]);
    const wm_menu_item_t items[] = {
        {TR("開く"), WM_ICON_FOLDER_OPEN, CMD_OPEN, false, false, false},
        {pinned ? TR("デスクトップから外す") : TR("デスクトップに置く"),
         pinned ? WM_ICON_CLOSE : WM_ICON_PIN, CMD_PIN, false, false, true},
    };
    wm_menu_open(state, x, y, items, sizeof(items) / sizeof(items[0]), run_app, app_index);
}
