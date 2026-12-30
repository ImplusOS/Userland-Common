#include "WM_Menu.h"

#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../Animation/WM_Animation.h"
#include "../Font/WM_Font.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <string.h>

#define ROW_H      WM_PX(32)
#define EDGE       WM_PX(4)
#define GAP        WM_PX(9)
#define ICON       WM_PX(18)
#define TEXT_LEFT  WM_PX(40)
#define TEXT_RIGHT WM_PX(24)
#define WIDTH_MIN  WM_PX(200u)
#define HALO       WM_PX(14)

static struct {
    wm_menu_item_t items[WM_MENU_ITEMS_MAX];
    uint32_t       count;
    wm_rect_t      box;
    int32_t        chosen;
    wm_menu_run_t  run;
    uint32_t       subject;
    uint64_t       opened_ms;
    int32_t        visual_dy;
} g_menu;

static float menu_eased(const wm_state_t *state, uint64_t now_ms)
{
    return wm_ease_out_cubic(wm_anim_progress(state, g_menu.opened_ms,
                                              WM_ANIM_MENU_MS, now_ms));
}

static int32_t menu_dy(const wm_state_t *state, uint64_t now_ms)
{
    const float e = menu_eased(state, now_ms);
    return -(int32_t)((1.0f - e) * (float)WM_PX(8) + 0.5f);
}

static wm_rect_t screen_rect(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static void damage(wm_state_t *state)
{
    const wm_rect_t b = g_menu.box;
    wm_region_add(&state->compositor.damage,
                  (wm_rect_t){b.x - HALO, b.y + g_menu.visual_dy - HALO,
                              b.w + (uint32_t)HALO * 2u,
                              b.h + (uint32_t)HALO * 2u}, screen_rect(state));
}

static bool inside(wm_rect_t r, int32_t x, int32_t y)
{
    return x >= r.x && y >= r.y && x < r.x + (int32_t)r.w && y < r.y + (int32_t)r.h;
}

static wm_rect_t row_rect(uint32_t index)
{
    int32_t y = g_menu.box.y + g_menu.visual_dy + EDGE + (int32_t)index * ROW_H;
    for (uint32_t i = 1u; i <= index; ++i) y += g_menu.items[i].separated ? GAP : 0;
    return (wm_rect_t){g_menu.box.x + EDGE, y, g_menu.box.w - (uint32_t)EDGE * 2u,
                       (uint32_t)ROW_H};
}

static int32_t row_at(int32_t x, int32_t y)
{
    for (uint32_t i = 0u; i < g_menu.count; ++i) {
        if (inside(row_rect(i), x, y)) return g_menu.items[i].disabled ? -1 : (int32_t)i;
    }
    return -1;
}

static void choose(wm_state_t *state, int32_t row)
{
    if (row == g_menu.chosen) return;
    g_menu.chosen = row;
    damage(state);
}

static void run_chosen(wm_state_t *state)
{
    if (g_menu.chosen < 0) return;
    const uint32_t command = g_menu.items[g_menu.chosen].command;
    const wm_menu_run_t run = g_menu.run;
    const uint32_t subject = g_menu.subject;
    wm_menu_close(state);
    run(state, command, subject);
}

bool wm_menu_is_open(void)
{
    return g_menu.count != 0u;
}

bool wm_menu_contains(int32_t x, int32_t y)
{
    return wm_menu_is_open() && inside(g_menu.box, x, y);
}

void wm_menu_open(wm_state_t *state, int32_t x, int32_t y, const wm_menu_item_t *items,
                  uint32_t count, wm_menu_run_t run, uint32_t subject)
{
    wm_menu_close(state);
    if (count == 0u) return;
    g_menu.count = wm_min_u32(count, WM_MENU_ITEMS_MAX);
    memcpy(g_menu.items, items, g_menu.count * sizeof(*items));
    g_menu.items[0].separated = false;
    g_menu.run = run;
    g_menu.subject = subject;
    g_menu.chosen = -1;

    uint32_t width = WIDTH_MIN, height = (uint32_t)EDGE * 2u;
    for (uint32_t i = 0u; i < g_menu.count; ++i) {
        const uint32_t text = wm_font_measure(&state->font, items[i].label, THEME_FONT_BODY);
        width = wm_max_u32(width, text + (uint32_t)(TEXT_LEFT + TEXT_RIGHT));
        height += (uint32_t)ROW_H + (g_menu.items[i].separated ? (uint32_t)GAP : 0u);
    }
    const wm_rect_t screen = screen_rect(state);
    if (x + (int32_t)width > (int32_t)screen.w) x -= (int32_t)width;
    if (y + (int32_t)height > (int32_t)screen.h) y -= (int32_t)height;
    g_menu.box = (wm_rect_t){wm_max_i32(x, 0), wm_max_i32(y, 0), width, height};
    g_menu.opened_ms = get_uptime_ms();
    g_menu.visual_dy = menu_dy(state, g_menu.opened_ms);
    damage(state);
}

void wm_menu_close(wm_state_t *state)
{
    if (!wm_menu_is_open()) return;
    const int32_t dy = g_menu.visual_dy;
    damage(state);
    g_menu.visual_dy = 0;
    if (dy != 0) damage(state);
    g_menu.count = 0u;
}

bool wm_menu_tick(wm_state_t *state, uint64_t now_ms)
{
    if (!state || !wm_menu_is_open()) return false;
    const float progress = wm_anim_progress(state, g_menu.opened_ms,
                                            WM_ANIM_MENU_MS, now_ms);
    const int32_t dy = menu_dy(state, now_ms);
    if (progress >= 1.0f && dy == g_menu.visual_dy) return false;
    const wm_rect_t b = g_menu.box;
    const wm_rect_t before = {b.x - HALO, b.y + g_menu.visual_dy - HALO,
                              b.w + (uint32_t)HALO * 2u, b.h + (uint32_t)HALO * 2u};
    g_menu.visual_dy = dy;
    const wm_rect_t after = {b.x - HALO, b.y + dy - HALO,
                             b.w + (uint32_t)HALO * 2u, b.h + (uint32_t)HALO * 2u};
    wm_region_add(&state->compositor.damage, wm_rect_union(before, after),
                  screen_rect(state));
    return true;
}

void wm_menu_hover(wm_state_t *state, int32_t x, int32_t y)
{
    if (wm_menu_contains(x, y)) choose(state, row_at(x, y));
}

void wm_menu_release(wm_state_t *state, int32_t x, int32_t y)
{
    if (!wm_menu_contains(x, y)) return;
    choose(state, row_at(x, y));
    run_chosen(state);
}

static void step(wm_state_t *state, int32_t by)
{
    int32_t row = g_menu.chosen < 0 && by < 0 ? 0 : g_menu.chosen;
    const int32_t count = (int32_t)g_menu.count;
    for (uint32_t tries = 0u; tries < g_menu.count; ++tries) {
        row = (row + by + count) % count;
        if (g_menu.items[row].disabled) continue;
        choose(state, row);
        return;
    }
}

void wm_menu_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    if (!event->pressed) return;
    switch (event->keycode) {
    case KEY_UP:      step(state, -1); break;
    case KEY_DOWN:    step(state, 1); break;
    case KEY_ENTER:
    case KEY_KPENTER:
    case KEY_SPACE:   run_chosen(state); break;
    case KEY_ESC:     wm_menu_close(state); break;
    default:          break;
    }
}

static void draw_row(wm_state_t *state, wm_canvas_t *canvas, uint32_t index)
{
    const theme_t *th = &state->theme.color;
    const wm_menu_item_t *item = &g_menu.items[index];
    const wm_rect_t row = row_rect(index);
    const bool chosen = g_menu.chosen == (int32_t)index;
    const float e = menu_eased(state, get_uptime_ms());
    const uint32_t pct = (uint32_t)(e * 100.0f + 0.5f);
    if (item->separated) {
        wm_canvas_fill(canvas, (wm_rect_t){row.x + EDGE, row.y - GAP / 2 - 1,
                                           row.w - (uint32_t)EDGE * 2u, 1u},
                       color_alpha(th->border, pct));
    }
    uint32_t ink = item->danger ? th->danger : th->text;
    uint32_t icon_ink = item->danger ? th->danger : th->text_dim;
    if (chosen) {
        wm_canvas_fill_rounded(canvas, row, THEME_RADIUS_SMALL,
                               color_alpha(item->danger ? th->danger : th->accent_soft, pct));
        ink = icon_ink = item->danger ? th->on_danger : th->text;
    }
    if (item->disabled) ink = icon_ink = color_alpha(th->text, THEME_DISABLED_PCT);
    ink = color_alpha(ink, pct);
    icon_ink = color_alpha(icon_ink, pct);
    if (item->icon >= 0) {
        wm_icon_draw(canvas, (wm_rect_t){row.x + WM_PX(10), row.y + (ROW_H - ICON) / 2,
                                         (uint32_t)ICON, (uint32_t)ICON},
                     (wm_icon_kind_t)item->icon, icon_ink);
    }
    wm_font_draw(&state->font, canvas, row.x + TEXT_LEFT - EDGE,
                 row.y + (ROW_H - (int32_t)THEME_FONT_BODY) / 2, item->label, ink,
                 THEME_FONT_BODY, 0u);
}

void wm_menu_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!wm_menu_is_open()) return;
    const uint64_t now_ms = get_uptime_ms();
    g_menu.visual_dy = menu_dy(state, now_ms);
    const float e = menu_eased(state, now_ms);
    const theme_t *th = &state->theme.color;
    const wm_rect_t b = {g_menu.box.x, g_menu.box.y + g_menu.visual_dy,
                         g_menu.box.w, g_menu.box.h};
    const wm_rect_t halo = {b.x - HALO, b.y - HALO, b.w + (uint32_t)HALO * 2u,
                            b.h + (uint32_t)HALO * 2u};
    if (!wm_rect_intersects(halo, canvas->clip)) return;
    const uint32_t pct = (uint32_t)(e * 100.0f + 0.5f);
    wm_canvas_popup_surface(canvas, b, THEME_RADIUS, WM_SHADOW_POPUP, THEME_SHADOW,
                            (uint8_t)(e * 255.0f + 0.5f),
                            color_alpha(th->border, pct), color_alpha(th->surface, pct));
    for (uint32_t i = 0u; i < g_menu.count; ++i) draw_row(state, canvas, i);
}
