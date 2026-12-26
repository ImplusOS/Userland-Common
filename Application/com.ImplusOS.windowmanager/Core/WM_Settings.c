#include "WM_Settings.h"

#include "WM_Assets.h"
#include "../Compositor/WM_Compositor.h"
#include "../Compositor/WM_Spatial.h"
#include "../IME/WM_Ime.h"
#include "../SceneGraph/WM_Node.h"
#include "../Theme/WM_Theme.h"
#include "../UI/WM_Taskbar.h"
#include "../Compositor/WM_Damage.h"
#include "../../../../Userland/API/Source/Audio.h"
#include "../../../../Userland/API/Source/Graphics.h"
#include "../../../../Userland/API/Source/IPC.h"
#include "../../../../Userland/API/Source/Language.h"
#include "../../../../Userland/API/Source/WM_Protocol.h"

#include <stdio.h>
#include <string.h>

static void damage_taskbar(wm_state_t *state)
{
    wm_region_add(&state->compositor.damage, wm_taskbar_rect(state),
                  (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                              state->compositor.framebuffer_height});
}

static void tell_applications(const wm_state_t *state)
{
    int32_t told[WM_MAX_WINDOWS];
    uint32_t count = 0u;
    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        const wm_window_t *window = state->scene.id_table[id];
        if (window == NULL || window->owner_pid <= 0) continue;
        bool known = false;
        for (uint32_t i = 0u; i < count && !known; ++i) {
            known = told[i] == window->owner_pid;
        }
        if (known) continue;
        told[count++] = window->owner_pid;
        wm_msg_header_t header;
        memset(&header, 0, sizeof(header));
        header.type = WM_SETTINGS_CHANGED;
        header.window_id = window->id;
        (void)ipc_send_message(window->owner_pid, &header, sizeof(header));
    }
}

void wm_settings_init(wm_state_t *state)
{
    (void)settings_load(&state->settings);
    (void)os_audio_set_volume(state->settings.volume, state->settings.muted);
}

void wm_settings_load_theme(wm_state_t *state)
{
    wm_scale_set(state->settings.scale);
    language_set(state->settings.language);
    wm_theme_set_defaults(&state->theme);
    (void)wm_theme_load(&state->theme,
        "/Userland/com.ImplusOS.windowmanager/Resource/Themes/Default.theme");
    (void)wm_theme_load(&state->theme, "/var/System/shell.theme");
    if (state->settings.mode != SETTINGS_MODE_THEME) {
        wm_theme_set_dark(&state->theme, state->settings.mode == SETTINGS_MODE_DARK);
    }
}

void wm_settings_apply_display(const wm_state_t *state)
{
    unsigned width = 0u;
    unsigned height = 0u;
    if (sscanf(state->settings.display, "%ux%u", &width, &height) != 2) return;
    display_topology_t topology;
    display_monitor_info_t monitor;
    if (display_get_topology(&topology) < 0 ||
        display_get_monitor_info(topology.primary_monitor, &monitor) < 0 ||
        (monitor.width == width && monitor.height == height)) return;
    for (uint32_t i = 0u; i < monitor.mode_count; ++i) {
        display_mode_info_t mode;
        if (display_get_monitor_mode_info(topology.primary_monitor, i, &mode) < 0 ||
            mode.width != width || mode.height != height) continue;
        (void)display_set_monitor_mode(topology.primary_monitor, i);
        return;
    }
}

static bool theme_changed(const wm_theme_t *before, const wm_theme_t *after)
{
    return memcmp(before, after, sizeof(*before)) != 0;
}

void wm_settings_reload(wm_state_t *state)
{
    const desktop_settings_t before = state->settings;
    const wm_theme_t old_theme = state->theme;
    (void)settings_load(&state->settings);
    (void)os_audio_set_volume(state->settings.volume, state->settings.muted);
    wm_settings_load_theme(state);
    const bool recolored = theme_changed(&old_theme, &state->theme) ||
                           before.language != state->settings.language;
    if (before.scale != state->settings.scale) wm_scene_refit(state);
    if (recolored || before.keyboard != state->settings.keyboard ||
        before.scale != state->settings.scale) tell_applications(state);
    if (before.ime_on != state->settings.ime_on) {
        wm_ime_set_enabled(state, state->settings.ime_on);
    }
    const bool repapered = strcmp(before.wallpaper, state->settings.wallpaper) != 0;
    if (repapered) {
        (void)wm_assets_reload_wallpaper(&state->assets, state->settings.wallpaper);
        wm_spatial_init(state);
    }
    if (repapered || recolored) {
        wm_compositor_generate_background(state);
        wm_compositor_damage_all(state);
    }
    (void)wm_taskbar_update_clock(state);
    damage_taskbar(state);
}

void wm_settings_store(wm_state_t *state)
{
    (void)settings_save(&state->settings);
}

void wm_settings_read_volume(wm_state_t *state)
{
    uint32_t percent = 0u;
    int muted = 0;
    if (os_audio_get_volume(&percent, &muted) == 0) {
        state->settings.volume = percent;
        state->settings.muted = muted != 0;
    }
}

void wm_settings_set_volume(wm_state_t *state, uint32_t percent, bool muted)
{
    state->settings.volume = percent;
    state->settings.muted = muted;
    (void)os_audio_set_volume(percent, muted);
    damage_taskbar(state);
}

void wm_settings_set_ime(wm_state_t *state, bool on)
{
    state->settings.ime_on = on;
    wm_ime_set_enabled(state, on);
    wm_settings_store(state);
    damage_taskbar(state);
}

void wm_settings_set_keyboard(wm_state_t *state, keymap_layout_t layout)
{
    if (state->settings.keyboard == layout) return;
    state->settings.keyboard = layout;
    wm_settings_store(state);
    tell_applications(state);
    damage_taskbar(state);
}
