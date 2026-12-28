#include "../../../../Userland/API/Source/Language.h"
#include "WM_TrayPanel.h"

#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../Core/WM_Settings.h"
#include "../Font/WM_Font.h"
#include "WM_Icons.h"
#include "WM_Taskbar.h"
#include "../../../../Userland/API/Source/Audio.h"

#include <stdio.h>
#include <string.h>

#define PANEL_W        WM_PX(320u)
#define PANEL_PAD      WM_PX(16)
#define SOUND_PANEL_H  WM_PX(112u)
#define ROW_H          WM_PX(44u)
#define TITLE_H        WM_PX(44u)
#define SLIDER_BOX     WM_PX(32)
#define SLIDER_TRACK   WM_PX(4u)
#define SLIDER_KNOB    WM_PX(16u)
#define VALUE_W        WM_PX(48)
#define VOLUME_STEP    5

#define INPUT_ROWS     (1u + (uint32_t)KEYMAP_COUNT)

static wm_rect_t screen_rect(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static void damage_panel(wm_state_t *state)
{
    wm_rect_t r = wm_tray_panel_rect(state);
    wm_region_add(&state->compositor.damage,
                  (wm_rect_t){r.x - WM_PX(12), r.y - WM_PX(12), r.w + WM_PX(24u), r.h + WM_PX(24u)},
                  screen_rect(state));
    wm_region_add(&state->compositor.damage, wm_taskbar_rect(state),
                  screen_rect(state));
}

wm_rect_t wm_tray_panel_rect(const wm_state_t *state)
{
    if (!state) return (wm_rect_t){0, 0, 0u, 0u};
    const uint32_t height = state->tray_panel.shown == WM_TRAY_PANEL_INPUT
                                ? TITLE_H + INPUT_ROWS * ROW_H + WM_PX(12u)
                                : SOUND_PANEL_H;
    const wm_rect_t dock = wm_taskbar_rect(state);
    wm_rect_t rest = {
        (int32_t)state->compositor.framebuffer_width - (int32_t)PANEL_W - WM_PX(10),
        dock.y - WM_PX(10) - (int32_t)height, PANEL_W, height
    };
    rest.y += wm_panel_slide_offset(&state->tray_anim, rest, dock.y);
    return rest;
}

bool wm_tray_panel_contains(const wm_state_t *state, int32_t x, int32_t y)
{
    return state && state->tray_panel.open != WM_TRAY_PANEL_NONE &&
           wm_rect_intersects((wm_rect_t){x, y, 1u, 1u}, wm_tray_panel_rect(state));
}

static wm_rect_t mute_rect(wm_rect_t panel)
{
    return (wm_rect_t){panel.x + PANEL_PAD - WM_PX(6), panel.y + WM_PX(60), (uint32_t)SLIDER_BOX, (uint32_t)SLIDER_BOX};
}

static wm_rect_t slider_rect(wm_rect_t panel)
{
    const int32_t left = panel.x + PANEL_PAD + SLIDER_BOX + WM_PX(4);
    const int32_t right = panel.x + (int32_t)panel.w - PANEL_PAD - VALUE_W;
    return (wm_rect_t){left, panel.y + WM_PX(60), (uint32_t)(right - left), (uint32_t)SLIDER_BOX};
}

static wm_rect_t row_rect(wm_rect_t panel, uint32_t row)
{
    return (wm_rect_t){panel.x + WM_PX(8), panel.y + (int32_t)(TITLE_H + row * ROW_H),
                       panel.w - WM_PX(16u), ROW_H - WM_PX(4u)};
}

static bool cursor_inside(const wm_state_t *state, wm_rect_t box)
{
    return wm_rect_intersects((wm_rect_t){(int32_t)state->scene.cursor_x,
                                          (int32_t)state->scene.cursor_y, 1u, 1u},
                              box);
}

static void draw_label(wm_state_t *state, wm_canvas_t *canvas, wm_rect_t box,
                       int32_t indent, const char *text, uint32_t color)
{
    wm_font_draw(&state->font, canvas, box.x + indent,
                 box.y + ((int32_t)box.h - (int32_t)THEME_FONT_BODY) / 2,
                 text, color, THEME_FONT_BODY,
                 box.w > (uint32_t)indent ? box.w - (uint32_t)indent : 0u);
}

static void draw_sound(wm_state_t *state, wm_canvas_t *canvas, wm_rect_t panel)
{
    const theme_t *th = &state->theme.color;
    const desktop_settings_t *s = &state->settings;
    const wm_rect_t mute = mute_rect(panel);
    if (cursor_inside(state, mute)) {
        wm_canvas_fill_rounded(canvas, mute, THEME_RADIUS_SMALL, th->accent_soft);
    }
    wm_icon_draw(canvas, (wm_rect_t){mute.x + WM_PX(6), mute.y + WM_PX(6), WM_PX(20u), WM_PX(20u)},
                 s->muted ? WM_ICON_VOLUME_MUTE : WM_ICON_VOLUME, th->text);

    const wm_rect_t slider = slider_rect(panel);
    const uint32_t reach = slider.w * s->volume / OS_AUDIO_VOLUME_MAX;
    const int32_t middle = slider.y + (int32_t)slider.h / 2;
    const uint32_t color = s->muted ? th->text_dim : th->accent;
    wm_canvas_fill_rounded(canvas,
        (wm_rect_t){slider.x, middle - (int32_t)SLIDER_TRACK / 2, slider.w, SLIDER_TRACK},
        SLIDER_TRACK / 2u, th->border);
    if (reach != 0u) {
        wm_canvas_fill_rounded(canvas,
            (wm_rect_t){slider.x, middle - (int32_t)SLIDER_TRACK / 2, reach, SLIDER_TRACK},
            SLIDER_TRACK / 2u, color);
    }
    wm_canvas_fill_rounded(canvas,
        (wm_rect_t){slider.x + (int32_t)reach - (int32_t)SLIDER_KNOB / 2,
                    middle - (int32_t)SLIDER_KNOB / 2, SLIDER_KNOB, SLIDER_KNOB},
        SLIDER_KNOB / 2u, color);

    char value[8];
    snprintf(value, sizeof(value), "%u", (unsigned)s->volume);
    const uint32_t width = wm_font_measure(&state->font, value, THEME_FONT_BODY);
    draw_label(state, canvas,
               (wm_rect_t){panel.x + (int32_t)panel.w - PANEL_PAD - (int32_t)width,
                           slider.y, width + WM_PX(4u), slider.h},
               0, value, th->text);
}

static void draw_switch(wm_canvas_t *canvas, const theme_t *th, wm_rect_t row, bool on)
{
    const wm_rect_t track = {row.x + (int32_t)row.w - WM_PX(48),
                             row.y + ((int32_t)row.h - WM_PX(20)) / 2, WM_PX(36u), WM_PX(20u)};
    wm_canvas_fill_rounded(canvas, track, WM_PX(10u), on ? th->accent : th->border);
    wm_canvas_fill_rounded(canvas,
        (wm_rect_t){track.x + (on ? WM_PX(18) : 2), track.y + 2, WM_PX(16u), WM_PX(16u)}, WM_PX(8u), th->surface);
}

static void draw_input(wm_state_t *state, wm_canvas_t *canvas, wm_rect_t panel)
{
    const theme_t *th = &state->theme.color;
    const desktop_settings_t *s = &state->settings;
    for (uint32_t row = 0u; row < INPUT_ROWS; ++row) {
        const wm_rect_t box = row_rect(panel, row);
        const bool chosen = row != 0u && (uint32_t)s->keyboard == row - 1u;
        if (chosen || cursor_inside(state, box)) {
            wm_canvas_fill_rounded(canvas, box, THEME_RADIUS_SMALL,
                                   chosen ? th->accent_soft : th->surface_alt);
        }
        if (row == 0u) {
            draw_label(state, canvas, box, WM_PX(12), TR("日本語入力"), th->text);
            draw_switch(canvas, th, box, s->ime_on);
        } else {
            draw_label(state, canvas, box, WM_PX(12),
                       keymap_label((keymap_layout_t)(row - 1u)), th->text);
        }
    }
}

void wm_tray_panel_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state || !canvas ||
        !wm_panel_visible(&state->tray_anim,
                          state->tray_panel.open != WM_TRAY_PANEL_NONE)) return;
    const wm_rect_t panel = wm_tray_panel_rect(state);
    const wm_rect_t halo = {panel.x - WM_PX(12), panel.y - WM_PX(12), panel.w + WM_PX(24u), panel.h + WM_PX(24u)};
    if (!wm_rect_intersects(halo, canvas->clip)) return;
    const theme_t *th = &state->theme.color;
    const wm_rect_t clip = wm_panel_begin_clip(state, canvas, &state->tray_anim);
    wm_canvas_popup_surface(canvas, panel, THEME_RADIUS_LARGE, WM_SHADOW_POPUP,
                            THEME_SHADOW, 255u, th->border,
                            th->surface);
    const bool input = state->tray_panel.shown == WM_TRAY_PANEL_INPUT;
    wm_font_draw_weight(&state->font, canvas, panel.x + PANEL_PAD, panel.y + WM_PX(14),
                 input ? TR("入力") : TR("音量"), th->text, THEME_FONT_LARGE,
                 panel.w - (uint32_t)PANEL_PAD * 2u, TEXT_WEIGHT_SEMIBOLD);
    if (input) {
        draw_input(state, canvas, panel);
    } else {
        draw_sound(state, canvas, panel);
    }
    wm_canvas_set_clip(canvas, clip);
}

void wm_tray_panel_close(wm_state_t *state)
{
    if (state->tray_panel.open == WM_TRAY_PANEL_NONE) return;
    damage_panel(state);
    if (state->tray_panel.dragging) wm_settings_store(state);
    state->tray_panel.open = WM_TRAY_PANEL_NONE;
    state->tray_panel.dragging = false;
}

void wm_tray_panel_toggle(wm_state_t *state, wm_tray_panel_kind_t kind)
{
    const wm_tray_panel_kind_t before = state->tray_panel.open;
    wm_tray_panel_close(state);
    if (before == kind) return;
    if (kind == WM_TRAY_PANEL_SOUND) wm_settings_read_volume(state);
    state->tray_panel.shown = kind;
    state->tray_panel.open = kind;
    damage_panel(state);
}

static void set_volume_at(wm_state_t *state, int32_t x)
{
    const wm_rect_t slider = slider_rect(wm_tray_panel_rect(state));
    int32_t at = x - slider.x;
    if (at < 0) at = 0;
    if (at > (int32_t)slider.w) at = (int32_t)slider.w;
    wm_settings_set_volume(state,
        ((uint32_t)at * OS_AUDIO_VOLUME_MAX + slider.w / 2u) / slider.w, false);
    damage_panel(state);
}

bool wm_tray_panel_press(wm_state_t *state, int32_t x, int32_t y)
{
    if (!wm_tray_panel_contains(state, x, y)) return false;
    const wm_rect_t point = {x, y, 1u, 1u};
    const wm_rect_t panel = wm_tray_panel_rect(state);
    if (state->tray_panel.open == WM_TRAY_PANEL_SOUND) {
        wm_rect_t slider = slider_rect(panel);
        slider.x -= (int32_t)SLIDER_KNOB / 2;
        slider.w += SLIDER_KNOB;
        if (wm_rect_intersects(point, mute_rect(panel))) {
            wm_settings_set_volume(state, state->settings.volume,
                                   !state->settings.muted);
            wm_settings_store(state);
            damage_panel(state);
        } else if (wm_rect_intersects(point, slider)) {
            state->tray_panel.dragging = true;
            set_volume_at(state, x);
        }
        return true;
    }
    for (uint32_t row = 0u; row < INPUT_ROWS; ++row) {
        if (!wm_rect_intersects(point, row_rect(panel, row))) continue;
        if (row == 0u) {
            wm_settings_set_ime(state, !state->settings.ime_on);
        } else {
            wm_settings_set_keyboard(state, (keymap_layout_t)(row - 1u));
        }
        damage_panel(state);
    }
    return true;
}

void wm_tray_panel_drag(wm_state_t *state, int32_t x)
{
    if (state->tray_panel.dragging) {
        set_volume_at(state, x);
    } else if (state->tray_panel.open != WM_TRAY_PANEL_NONE) {
        damage_panel(state);
    }
}

void wm_tray_panel_release(wm_state_t *state)
{
    if (!state->tray_panel.dragging) return;
    state->tray_panel.dragging = false;
    wm_settings_store(state);
}

void wm_sound_change_volume(wm_state_t *state, int32_t steps)
{
    int32_t next = (int32_t)state->settings.volume + steps * VOLUME_STEP;
    if (next < 0) next = 0;
    if (next > (int32_t)OS_AUDIO_VOLUME_MAX) next = (int32_t)OS_AUDIO_VOLUME_MAX;
    wm_settings_set_volume(state, (uint32_t)next, false);
    wm_settings_store(state);
    damage_panel(state);
}
