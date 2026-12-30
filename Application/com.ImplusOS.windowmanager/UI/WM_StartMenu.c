#include "../../../../Userland/API/Source/Language.h"
#include "WM_StartMenu.h"

#include "../Compositor/WM_Raster.h"
#include "../Font/WM_Font.h"
#include "WM_Taskbar.h"
#include "WM_Icons.h"
#include "../Core/WM_Assets.h"
#include "../Animation/WM_Animation.h"
#include "../Linux/WM_DesktopEntry.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Userland/API/Source/File.h"
#include "../../../../Userland/API/Source/Session.h"

#include <string.h>
#include <stdio.h>

static const char *sm_session_user(void)
{
    static char name[64];
    static int loaded = 0;
    if (!loaded) {
        loaded = 1;
        name[0] = '\0';
        session_t session;
        if (session_get(&session)) snprintf(name, sizeof(name), "%s", session.user);
        if (!name[0]) { name[0] = 'U'; name[1] = 's'; name[2] = 'e'; name[3] = 'r'; name[4] = '\0'; }
    }
    return name;
}

static bool str_icontains(const char *haystack, const char *needle)
{
    if (!needle || !needle[0]) return true;
    if (!haystack) return false;
    for (const char *h = haystack; *h; h++) {
        const char *n = needle;
        const char *p = h;
        while (*n && *p) {
            char ch = *p >= 'A' && *p <= 'Z' ? (char)(*p + 32) : *p;
            char cn = *n >= 'A' && *n <= 'Z' ? (char)(*n + 32) : *n;
            if (ch != cn) break;
            n++; p++;
        }
        if (!*n) return true;
    }
    return false;
}

static bool app_matches(const wm_launcher_app_t *app, const char *query)
{
    if (!query || !query[0]) return true;
    return str_icontains(app->name, query) || str_icontains(TR(app->name), query) ||
           str_icontains(app->comment, query) ||
           str_icontains(app->argument, query) ||
           str_icontains(app->path, query) ||
           str_icontains(wm_app_category_label(app->category), query);
}

bool wm_start_menu_input_char(wm_state_t *state, char ch)
{
    if (!state || !state->launcher_open) return false;
    if (ch < 0x20 || state->search_len >= WM_SEARCH_MAX - 1u) return false;
    state->search_text[state->search_len++] = ch;
    state->search_text[state->search_len] = '\0';
    wm_scroll_reset(&state->launcher_scroll);

    state->launcher_selected_index = -1;
    return true;
}

bool wm_start_menu_input_backspace(wm_state_t *state)
{
    if (!state || !state->launcher_open || state->search_len == 0u) return false;
    state->search_text[--state->search_len] = '\0';
    wm_scroll_reset(&state->launcher_scroll);
    state->launcher_selected_index = -1;
    return true;
}

wm_rect_t wm_start_menu_rect(const wm_state_t *state)
{
    if (!state) return (wm_rect_t){0, 0, 0, 0};
    wm_rect_t dock = wm_taskbar_rect(state);
    uint32_t width  = wm_min_u32(WM_PX(520u), state->compositor.framebuffer_width);
#if WM_TASKBAR_AT_TOP
    uint32_t max_h = state->compositor.framebuffer_height >
        (uint32_t)(dock.y + (int32_t)dock.h + WM_PX(16u)) ?
        state->compositor.framebuffer_height -
        (uint32_t)(dock.y + (int32_t)dock.h) - WM_PX(16u) : 0u;
    uint32_t height = wm_min_u32(WM_PX(680u), max_h);
    int32_t y = dock.y + (int32_t)dock.h + WM_PX(6);
#else
    uint32_t max_h = dock.y > WM_PX(16) ? (uint32_t)dock.y - WM_PX(16u) : 0u;
    uint32_t height = wm_min_u32(WM_PX(680u), max_h);
    int32_t y = dock.y - (int32_t)height - WM_PX(6);
    if (y < 0) y = 0;
    wm_rect_t rest = {WM_PX(4), y, width, height};
    y += wm_panel_slide_offset(&state->launcher_anim, rest, dock.y);
#endif
    return (wm_rect_t){WM_PX(4), y, width, height};
}

#define SM_HEADER_PAD_TOP   WM_PX(12u)
#define SM_SEARCH_H         WM_PX(44u)
#define SM_LABEL_PAD        WM_PX(14u)
#define SM_CARD_PAD_X       WM_PX(4u)
#define SM_CARD_PAD_Y       WM_PX(9u)
#define SM_CARD_GAP         WM_PX(2u)
#define SM_FOOTER_H         WM_PX(56u)
#define SM_FOOTER_PAD       WM_PX(12u)
#define SM_SESSION_BTN      WM_PX(40u)

static uint32_t sm_header_height(void)
{
    return SM_HEADER_PAD_TOP - WM_PX(5u);
}

static uint32_t sm_label_height(void)
{

    return (uint32_t)(THEME_FONT_SMALL + 0.5f) + WM_PX(18u);
}

static uint32_t sm_card_height(void)
{

    uint32_t name_h = (uint32_t)(THEME_FONT_BODY + 0.5f) + WM_PX(4u);
    uint32_t content = SM_CARD_PAD_Y + name_h + SM_CARD_PAD_Y;
    uint32_t icon_area = SM_CARD_PAD_X + WM_PX(36u) + SM_CARD_PAD_X;
    return content > icon_area ? content : icon_area;
}

#define SM_SEARCH_GAP WM_PX(5u)

static uint32_t sm_content_top(void)
{
    return sm_header_height() + SM_SEARCH_GAP + SM_SEARCH_H +
           sm_label_height();
}

static uint32_t sm_viewport_bottom(void)
{
    return sm_content_top() + sm_card_height() + WM_PX(8u);
}

static wm_rect_t app_viewport_rect(const wm_state_t *state)
{
    wm_rect_t menu = wm_start_menu_rect(state);
    uint32_t top = sm_content_top();
    uint32_t bottom = sm_viewport_bottom();
    uint32_t height = menu.h > bottom ? menu.h - bottom : 0u;
    uint32_t width  = menu.w > WM_PX(24u) ? menu.w - WM_PX(24u) : 0u;
    return (wm_rect_t){menu.x + WM_PX(12), (int32_t)(menu.y + (int32_t)top), width, height};
}

static uint32_t row_pitch(void)
{
    return sm_card_height() + SM_CARD_GAP;
}

static uint32_t content_height(const wm_state_t *state)
{
    return state->filter_count == 0u ? 0u :
        state->filter_count * row_pitch() - SM_CARD_GAP;
}

static void rebuild_filter_cache(wm_state_t *state)
{
    const uint32_t capacity =
        (uint32_t)(sizeof(state->menu_rows) / sizeof(state->menu_rows[0]));

    state->filter_count = 0u;
    for (uint32_t i = 0; i < state->assets.app_count; i++) {
        const wm_launcher_app_t *app = &state->assets.apps[i];
        if (!app_matches(app, state->search_text)) continue;
        if (state->filter_count >= capacity) break;
        state->menu_rows[state->filter_count++] = (uint16_t)i;
    }
}

static uint32_t filter_key(const wm_state_t *state)
{
    return (state->search_len << 16) | state->assets.app_count;
}

static void ensure_filter_cache(wm_state_t *state)
{
    if (state->filter_generation != filter_key(state)) {
        rebuild_filter_cache(state);
        state->filter_generation = filter_key(state);
    }
}

static float max_scroll(const wm_state_t *state)
{
    wm_rect_t vp = app_viewport_rect(state);
    uint32_t content = content_height(state);
    return content > vp.h ? (float)(content - vp.h) : 0.0f;
}

void wm_start_menu_clamp_scroll(wm_state_t *state)
{
    if (!state) return;
    ensure_filter_cache(state);
    wm_scroll_clamp(&state->launcher_scroll, max_scroll(state));
}

bool wm_start_menu_scroll(wm_state_t *state, int32_t delta_px)
{
    if (!state || !state->launcher_open || delta_px == 0) return false;
    ensure_filter_cache(state);
    return wm_scroll_to(&state->launcher_scroll,
                        state->launcher_scroll.target + (float)delta_px,
                        max_scroll(state));
}

bool wm_start_menu_scroll_page(wm_state_t *state, int32_t pages)
{
    if (!state) return false;

    wm_rect_t vp = app_viewport_rect(state);
    int32_t page = (int32_t)vp.h - (int32_t)row_pitch();
    if (page < (int32_t)row_pitch()) page = (int32_t)row_pitch();
    return wm_start_menu_scroll(state, pages * page);
}

static float cascade_eased(const wm_state_t *state, uint32_t row)
{
    if (!state) return 1.0f;
    const wm_panel_anim_t *anim = &state->launcher_anim;
    if (!anim->active || !anim->shown || state->settings.reduce_motion) return 1.0f;
    const uint32_t pitch = row_pitch();
    const uint32_t first = pitch != 0u ?
        (uint32_t)wm_scroll_offset(&state->launcher_scroll) / pitch : 0u;
    const float delay = row > first ? (float)(row - first) * 25.0f : 0.0f;
    const float t = (1.0f - anim->hidden) * 200.0f;
    return wm_ease_out_cubic((t - delay) / 150.0f);
}

static wm_rect_t card_rect(const wm_state_t *state, uint32_t row)
{
    wm_rect_t vp = app_viewport_rect(state);
    const float e = cascade_eased(state, row);
    const int32_t dy = (int32_t)((1.0f - e) * (float)WM_PX(10) + 0.5f);
    return (wm_rect_t){
        vp.x,
        vp.y + (int32_t)(row * row_pitch()) -
            wm_scroll_offset(&state->launcher_scroll) + dy,
        vp.w,
        sm_card_height()
    };
}

static void visible_rows(const wm_state_t *state, uint32_t *first, uint32_t *last)
{
    wm_rect_t vp = app_viewport_rect(state);
    uint32_t offset = (uint32_t)wm_scroll_offset(&state->launcher_scroll);
    uint32_t pitch = row_pitch();
    *first = offset / pitch;
    *last = (offset + vp.h + pitch - 1u) / pitch + 1u;
    if (*last > state->filter_count) *last = state->filter_count;
    if (*first > *last) *first = *last;
}

static wm_rect_t sm_footer_rect(wm_rect_t menu)
{
    uint32_t footer_top = menu.h > SM_FOOTER_H ? menu.h - SM_FOOTER_H : 0u;
    return (wm_rect_t){menu.x + 1, menu.y + (int32_t)footer_top,
                       menu.w - 2u, SM_FOOTER_H};
}

static const struct {
    wm_launcher_action_kind_t action;
    wm_icon_kind_t icon;
} SM_SESSION_BUTTONS[] = {
    {WM_LAUNCHER_ACTION_SHUTDOWN, WM_ICON_POWER},
    {WM_LAUNCHER_ACTION_REBOOT, WM_ICON_RESTART},
    {WM_LAUNCHER_ACTION_SLEEP, WM_ICON_SLEEP},
    {WM_LAUNCHER_ACTION_SIGN_OUT, WM_ICON_LOGOUT},
    {WM_LAUNCHER_ACTION_SWITCH_USER, WM_ICON_PERSON},
    {WM_LAUNCHER_ACTION_LOCK, WM_ICON_LOCK},
};
#define SM_SESSION_BUTTON_COUNT \
    (sizeof(SM_SESSION_BUTTONS) / sizeof(SM_SESSION_BUTTONS[0]))

static wm_rect_t sm_session_button_rect(wm_rect_t menu, uint32_t index)
{
    wm_rect_t footer = sm_footer_rect(menu);
    int32_t right = menu.x + (int32_t)menu.w - WM_PX(12);
    int32_t x = right - (int32_t)SM_SESSION_BTN -
                (int32_t)index * ((int32_t)SM_SESSION_BTN + WM_PX(4));
    return (wm_rect_t){x, footer.y + WM_PX(8), SM_SESSION_BTN, SM_SESSION_BTN};
}

static void draw_menu(wm_state_t *state, wm_canvas_t *canvas);

void wm_start_menu_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state || !canvas ||
        !wm_panel_visible(&state->launcher_anim, state->launcher_open)) return;
    wm_rect_t clip = wm_panel_begin_clip(state, canvas, &state->launcher_anim);
    draw_menu(state, canvas);
    wm_canvas_set_clip(canvas, clip);
}

static void draw_menu(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state || !canvas ||
        !wm_panel_visible(&state->launcher_anim, state->launcher_open)) return;
    wm_rect_t menu = wm_start_menu_rect(state);
    if (menu.w == 0u || menu.h == 0u) return;

    wm_rect_t halo = {menu.x - WM_PX(12), menu.y - WM_PX(6), menu.w + WM_PX(24u), menu.h + WM_PX(24u)};
    if (!wm_rect_intersects(halo, canvas->clip)) return;
    ensure_filter_cache(state);
    wm_start_menu_clamp_scroll(state);

    const theme_t *th = &state->theme.color;
    uint32_t radius = THEME_RADIUS_LARGE;
    uint32_t container = th->surface;

    wm_canvas_popup_surface(canvas, menu, radius, WM_SHADOW_POPUP,
                            THEME_SHADOW, 255u,
                            th->border, container);

    uint32_t sep_y = sm_header_height();

    {
        int32_t sb_y = menu.y + (int32_t)sep_y + (int32_t)SM_SEARCH_GAP;
        wm_rect_t sb = {menu.x + WM_PX(12), sb_y, menu.w - WM_PX(24u), SM_SEARCH_H};
        uint32_t sb_radius = wm_pill_radius(sb.w, sb.h);

        if (state->search_active)
            wm_canvas_stroke_rounded(canvas, sb, sb_radius, 2u, th->accent);
        uint32_t isz = WM_PX(20u);
        wm_icon_draw(canvas,
            (wm_rect_t){sb.x + WM_PX(14), sb.y + (int32_t)(sb.h - isz)/2, isz, isz},
            WM_ICON_SEARCH, th->text_dim);
        const char *display = state->search_len > 0u ?
            state->search_text : TR("アプリを検索");
        uint32_t tc = state->search_len > 0u ?
            th->text : th->text_dim;
        int32_t text_x = sb.x + WM_PX(46);
        int32_t text_y = sb.y + ((int32_t)sb.h - (int32_t)THEME_FONT_LARGE) / 2;
        wm_font_draw(&state->font, canvas, text_x, text_y,
                     display, tc, THEME_FONT_LARGE,
                     sb.w > WM_PX(60u) ? sb.w - WM_PX(60u) : 0u);
        if (state->search_active && state->search_len > 0u) {
            uint32_t cursor_x = (uint32_t)text_x +
                wm_font_measure(&state->font, state->search_text, THEME_FONT_LARGE);
            wm_canvas_fill(canvas,
                (wm_rect_t){(int32_t)cursor_x, text_y - 2,
                            2u, (uint32_t)THEME_FONT_LARGE + WM_PX(4u)},
                th->accent);
        }
    }

    {
        int32_t label_y = menu.y + (int32_t)sep_y + (int32_t)SM_SEARCH_GAP +
                          (int32_t)SM_SEARCH_H + WM_PX(10);
        char label[64];
        (void)snprintf(label, sizeof(label), "%s (%u)",
                       state->search_len > 0u ? TR("検索結果") : TR("すべてのアプリ"),
                       (unsigned)state->assets.app_count);
        if (state->search_len > 0u)
            (void)snprintf(label, sizeof(label), TR("検索結果 (%u)"),
                           (unsigned)state->filter_count);
        wm_font_draw(&state->font, canvas, menu.x + (int32_t)SM_LABEL_PAD, label_y,
                     label, th->text_dim, THEME_FONT_SMALL,
                     menu.w > WM_PX(28u) ? menu.w - WM_PX(28u) : 0u);
    }

    {
        wm_rect_t vp = app_viewport_rect(state);
        wm_rect_t old_clip = canvas->clip;
        wm_canvas_set_clip(canvas, wm_rect_intersection(old_clip, vp));
        if (canvas->clip.w == 0u || canvas->clip.h == 0u) goto list_done;

        uint32_t total = state->filter_count;
        uint32_t first_row, last_row;
        visible_rows(state, &first_row, &last_row);

        for (uint32_t row = first_row; row < last_row; ++row) {
            wm_rect_t card = card_rect(state, row);
            uint32_t app_index = state->menu_rows[row];
            wm_launcher_app_t *app = &state->assets.apps[app_index];

            bool pointed = state->launcher_hover_index == (int32_t)app_index;
            bool selected = state->launcher_hover_index < 0 &&
                state->launcher_selected_index == (int32_t)app_index;
            const float cascade = cascade_eased(state, row);
            const uint32_t cascade_pct = (uint32_t)(cascade * 100.0f + 0.5f);
            uint32_t row_radius = THEME_RADIUS;
            uint32_t row_container = container;
            uint32_t on_row = th->text;
            uint32_t on_row_dim = th->text_dim;
            if (selected) {
                row_container = th->accent_soft;
                on_row = th->text;
                on_row_dim = th->text;
                wm_canvas_fill_rounded(canvas, card, row_radius,
                                       color_alpha(row_container, cascade_pct));
            } else if (pointed) {
                row_container = color_mix(container, th->text,
                                                  THEME_HOVER_PCT);
                wm_canvas_fill_rounded(canvas, card, row_radius,
                                       color_alpha(row_container, cascade_pct));
            }

            wm_rect_t icon_rect = {card.x + WM_PX(10), card.y + (int32_t)(card.h - WM_PX(36u)) / 2,
                                   WM_PX(36u), WM_PX(36u)};
            if (app->icon_pixels) {
                wm_canvas_blit_scaled(canvas, icon_rect, app->icon_pixels,
                                      app->icon_width, app->icon_height,
                                      (uint8_t)(cascade * 255.0f + 0.5f),
                                      THEME_RADIUS);
            } else if (app->vector_icon >= 0) {
                wm_canvas_fill_rounded(canvas, icon_rect,
                    wm_pill_radius(icon_rect.w, icon_rect.h),
                    color_alpha(th->accent_soft, cascade_pct));
                wm_icon_draw(canvas,
                    (wm_rect_t){icon_rect.x + WM_PX(8), icon_rect.y + WM_PX(8),
                                icon_rect.w - WM_PX(16u), icon_rect.h - WM_PX(16u)},
                    (wm_icon_kind_t)app->vector_icon, color_alpha(th->text, cascade_pct));
            } else {
                wm_canvas_fill_rounded(canvas, icon_rect,
                    wm_pill_radius(icon_rect.w, icon_rect.h),
                    color_alpha(th->accent_soft, cascade_pct));
                const char *badge = app->badge[0] ? app->badge : "?";
                uint32_t badge_w = wm_font_measure(&state->font, badge,
                                                   THEME_FONT_BODY);
                wm_font_draw(&state->font, canvas,
                             icon_rect.x + (int32_t)(icon_rect.w - badge_w)/2,
                             icon_rect.y +
                                 (int32_t)(icon_rect.h - (uint32_t)THEME_FONT_BODY)/2,
                             badge, color_alpha(th->text, cascade_pct),
                             THEME_FONT_BODY, WM_PX(32u));
            }

            uint32_t text_limit = card.w > WM_PX(72u) ? card.w - WM_PX(72u) : 0u;
            if (app->linux_backed) {
                const char *chip = "Linux";
                uint32_t chip_w = wm_font_measure(&state->font, chip,
                                                  THEME_FONT_SMALL) + WM_PX(18u);
                uint32_t chip_h = (uint32_t)(THEME_FONT_SMALL + 0.5f) + WM_PX(10u);
                wm_rect_t chip_rect = {card.x + (int32_t)card.w - (int32_t)chip_w - WM_PX(14),
                                       card.y + (int32_t)(card.h - chip_h) / 2,
                                       chip_w, chip_h};
                wm_canvas_stroke_rounded(canvas, chip_rect,
                    THEME_RADIUS,
                    1u, color_alpha(th->border, cascade_pct));
                wm_font_draw(&state->font, canvas, chip_rect.x + WM_PX(9),
                             chip_rect.y + WM_PX(5), chip,
                             color_alpha(on_row_dim, cascade_pct),
                             THEME_FONT_SMALL, chip_w);
                uint32_t consumed = chip_w + WM_PX(20u);
                text_limit = text_limit > consumed ? text_limit - consumed : 0u;
            }

            int32_t name_y = card.y +
                ((int32_t)card.h - (int32_t)THEME_FONT_BODY) / 2;
            wm_font_draw(&state->font, canvas,
                         card.x + WM_PX(58), name_y,
                         TR(app->name), color_alpha(on_row, cascade_pct),
                         THEME_FONT_BODY, text_limit);
        }

        if (total == 0u) {
            wm_font_draw(&state->font, canvas,
                         vp.x + WM_PX(16), vp.y + WM_PX(20),
                         TR("一致するアプリはありません"), th->text_dim,
                         THEME_FONT_BODY, vp.w > WM_PX(32u) ? vp.w - WM_PX(32u) : 0u);
        }

        float limit = max_scroll(state);
        uint32_t content = content_height(state);
        if (limit > 0.0f && vp.h >= WM_PX(24u) && content > 0u) {
            wm_rect_t track = {vp.x + (int32_t)vp.w - WM_PX(5), vp.y, WM_PX(4u), vp.h};
            wm_canvas_fill_rounded(canvas, track, 2u, th->border);
            uint32_t thumb_h = (uint32_t)(((uint64_t)vp.h * vp.h) / content);
            if (thumb_h < WM_PX(24u)) thumb_h = WM_PX(24u);
            if (thumb_h > vp.h) thumb_h = vp.h;
            uint32_t travel = vp.h - thumb_h;
            float at = (float)wm_scroll_offset(&state->launcher_scroll) / limit;
            if (at > 1.0f) at = 1.0f;
            uint32_t thumb_y = (uint32_t)(at * (float)travel + 0.5f);
            wm_canvas_fill_rounded(canvas,
                (wm_rect_t){track.x, track.y + (int32_t)thumb_y, WM_PX(4u), thumb_h},
                2u, th->text_dim);
        }
list_done:
        canvas->clip = old_clip;
    }

    {
        wm_rect_t footer = sm_footer_rect(menu);
        wm_canvas_fill(canvas,
            (wm_rect_t){menu.x + WM_PX(12), footer.y, menu.w - WM_PX(24u), 1u},
            th->border);

        wm_rect_t avatar = {footer.x + (int32_t)SM_FOOTER_PAD, footer.y + WM_PX(12), WM_PX(32u), WM_PX(32u)};
        wm_canvas_fill_rounded(canvas, avatar,
            wm_pill_radius(avatar.w, avatar.h),
            th->accent_soft);
        char initial[4] = {sm_session_user()[0], '\0', '\0', '\0'};
        uint32_t initial_w = wm_font_measure(&state->font, initial,
                                             THEME_FONT_BODY);
        wm_font_draw(&state->font, canvas,
                     avatar.x + (int32_t)(avatar.w - initial_w) / 2,
                     avatar.y + (int32_t)(avatar.h - (uint32_t)THEME_FONT_BODY) / 2,
                     initial, th->text, THEME_FONT_BODY, WM_PX(24u));
        wm_font_draw(&state->font, canvas,
                     avatar.x + (int32_t)avatar.w + WM_PX(12),
                     avatar.y + (int32_t)(avatar.h - (uint32_t)THEME_FONT_BODY) / 2,
                     sm_session_user(), th->text, THEME_FONT_BODY,
                     menu.w > WM_PX(304u) ? menu.w - WM_PX(304u) : 0u);

        for (uint32_t i = 0u; i < SM_SESSION_BUTTON_COUNT; ++i) {
            const wm_rect_t b = sm_session_button_rect(menu, i);
            const bool off = SM_SESSION_BUTTONS[i].action == WM_LAUNCHER_ACTION_SHUTDOWN;
            if (off) wm_canvas_fill_rounded(canvas, b, wm_pill_radius(b.w, b.h), th->accent);
            wm_icon_draw(canvas, (wm_rect_t){b.x + WM_PX(10), b.y + WM_PX(10), WM_PX(20u), WM_PX(20u)},
                         SM_SESSION_BUTTONS[i].icon, off ? th->on_accent : th->text_dim);
        }
    }
}

wm_launcher_action_t wm_start_menu_hit_test(wm_state_t *state, int32_t x, int32_t y)
{
    wm_launcher_action_t result = {WM_LAUNCHER_ACTION_NONE, 0u};
    if (!state || !state->launcher_open) return result;
    wm_rect_t menu = wm_start_menu_rect(state);
    if (!wm_rect_intersects((wm_rect_t){x, y, 1u, 1u}, menu)) return result;

    wm_rect_t point = {x, y, 1u, 1u};
    for (uint32_t i = 0u; i < SM_SESSION_BUTTON_COUNT; ++i) {
        if (!wm_rect_intersects(point, sm_session_button_rect(menu, i))) continue;
        result.kind = SM_SESSION_BUTTONS[i].action;
        return result;
    }

    wm_rect_t vp = app_viewport_rect(state);
    if (wm_rect_intersects((wm_rect_t){x, y, 1u, 1u}, vp)) {
        ensure_filter_cache(state);
        uint32_t first_row, last_row;
        visible_rows(state, &first_row, &last_row);
        for (uint32_t row = first_row; row < last_row; ++row) {
            if (wm_rect_intersects((wm_rect_t){x, y, 1u, 1u}, card_rect(state, row))) {
                result.kind = WM_LAUNCHER_ACTION_APP;
                result.app_index = state->menu_rows[row];
                return result;
            }
        }
    }
    return result;
}

wm_rect_t wm_start_menu_list_rect(const wm_state_t *state)
{
    if (!state) return (wm_rect_t){0, 0, 0u, 0u};
    return app_viewport_rect(state);
}

static int32_t row_of_app(const wm_state_t *state, int32_t app_index);

bool wm_start_menu_app_rect(wm_state_t *state, int32_t app_index, wm_rect_t *out)
{
    if (!state || !out || app_index < 0) return false;
    ensure_filter_cache(state);
    int32_t row = row_of_app(state, app_index);
    if (row < 0) return false;
    wm_rect_t r = wm_rect_intersection(card_rect(state, (uint32_t)row),
                                       app_viewport_rect(state));
    if (r.w == 0u || r.h == 0u) return false;
    *out = r;
    return true;
}

static int32_t row_of_app(const wm_state_t *state, int32_t app_index)
{
    if (app_index < 0) return -1;
    for (uint32_t row = 0; row < state->filter_count; ++row) {
        if ((int32_t)state->menu_rows[row] == app_index) return (int32_t)row;
    }
    return -1;
}

static void scroll_row_into_view(wm_state_t *state, uint32_t row)
{
    wm_rect_t vp = app_viewport_rect(state);
    float top = (float)(row * row_pitch());
    float bottom = top + (float)sm_card_height();
    float target = state->launcher_scroll.target;
    if (top < target) target = top;
    else if (bottom > target + (float)vp.h) target = bottom - (float)vp.h;
    (void)wm_scroll_to(&state->launcher_scroll, target, max_scroll(state));
}

bool wm_start_menu_move_selection(wm_state_t *state, int32_t delta)
{
    if (!state || !state->launcher_open || delta == 0) return false;
    ensure_filter_cache(state);
    if (state->filter_count == 0u) return false;

    int32_t row = row_of_app(state, state->launcher_selected_index);

    if (row < 0) row = delta > 0 ? -1 : (int32_t)state->filter_count;
    row += delta;
    if (row < 0) row = 0;
    if (row >= (int32_t)state->filter_count) row = (int32_t)state->filter_count - 1;

    scroll_row_into_view(state, (uint32_t)row);
    state->launcher_selected_index = (int32_t)state->menu_rows[row];

    state->launcher_hover_index = -1;
    return true;
}

int32_t wm_start_menu_launch_selected(wm_state_t *state)
{
    if (!state || !state->launcher_open) return -1;
    ensure_filter_cache(state);

    int32_t chosen = state->launcher_hover_index >= 0
        ? state->launcher_hover_index : state->launcher_selected_index;
    if (row_of_app(state, chosen) >= 0 && (uint32_t)chosen < state->assets.app_count) {
        return wm_assets_launch(&state->assets.apps[chosen]);
    }
    if (state->filter_count > 0u && state->menu_rows[0] < state->assets.app_count)
        return wm_assets_launch(&state->assets.apps[state->menu_rows[0]]);
    return -1;
}
