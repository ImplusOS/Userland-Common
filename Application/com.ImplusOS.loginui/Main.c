#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Desks.h"
#include "Snapshots.h"
#include "FileShare.h"
#include "RemoteLogin.h"
#include "Language.h"
#include "File.h"
#include "Graphics.h"
#include "Input.h"
#include "Process.h"
#include "Session.h"
#include "Settings.h"
#include "Theme.h"
#include "TimeZone.h"
#include "Window.h"
#include "../../API/Source/Time.h"

#include "Core/WM_Assets.h"
#include "Compositor/WM_Raster.h"
#include "Font/WM_Font.h"
#include "Theme/WM_Theme.h"
#include "UI/WM_Icons.h"

#include "../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include "Firewall.h"
#include "Accounts.h"
#include "Clipboard.h"
#include "Layers.h"

#define WM_DIR          "/Userland/com.ImplusOS.windowmanager"
#define WALLPAPER_PATH  WM_DIR "/Resource/Background.png"
#define LOGO_PATH       WM_DIR "/Resource/Icons/Logo.png"
#define THEME_SHIPPED   WM_DIR "/Resource/Themes/Default.theme"
#define THEME_USER      "/var/System/shell.theme"

#define AUTOLOGIN_FILE  "/var/System/autologin"
#define AUTOLOGIN_SEED  "/Userland/com.ImplusOS.loginui/Resource/autologin.conf"

#define DESK_POLL_MS       100u
#define DESK_START_POLL_MS 20u

#define ROW_H       WM_PX(48)
#define CTRL_H      WM_PX(36)
#define LIST_PAD    WM_PX(4)
#define LABEL_H     WM_PX(22)
#define PAD         WM_PX(20)

#define WINDOW_W    WM_PX(400u)
#define LIST_ROWS_MAX 4u

#define TB_PAD          WM_PX(3)
#define TB_TRAY_ICON_W  WM_PX(34u)
#define TB_CLOCK_PAD    WM_PX(8)
#define TB_CLOCK_MARGIN WM_PX(6)
#define TB_CLOCK_FONT   (THEME_FONT_SMALL - 1.0f)
#define TB_ICON_SZ      WM_PX(18u)

#define DECOR_ICON_SIZE   WM_PX(16u)
#define DECOR_SHADOW_PCT  25u
#define BTN_GLYPH         WM_PX(16u)

#define POWER_MENU_W    WM_PX(208u)
#define POWER_ROW_H     WM_PX(40u)

enum {
    C_NONE = 0,
    C_CLOSE,
    C_LIST,
    C_PASSWORD,
    C_NEW,
    C_SIGNIN,
    C_NAME,
    C_NEWPW,
    C_NEWPW2,
    C_CANCEL,
    C_CREATE,
    C_POWER,
    C_KEYBOARD,
    C_RESTART,
    C_SHUTDOWN,
    C_ROW = 100,
};

typedef enum { VIEW_SIGNIN, VIEW_CREATE } view_t;

typedef struct {
    char     buf[128];
    uint32_t len;
} field_t;

typedef struct {
    wm_rect_t frame;
    wm_rect_t close;
    int32_t   y_heading;
    int32_t   y_subheading;

    wm_rect_t list;
    uint32_t  rows;
    int32_t   y_pw_label;
    wm_rect_t pw;
    wm_rect_t btn_new;
    wm_rect_t btn_signin;

    int32_t   y_name_label;
    wm_rect_t name;
    int32_t   y_name_hint;
    int32_t   y_npw_label;
    wm_rect_t npw;
    int32_t   y_npw2_label;
    wm_rect_t npw2;
    wm_rect_t btn_cancel;
    wm_rect_t btn_create;

    int32_t   y_status;

    wm_rect_t dock;
    wm_rect_t logo;
    wm_rect_t power;
    wm_rect_t keyboard;
    wm_rect_t clock;
    wm_rect_t menu;
    wm_rect_t menu_restart;
    wm_rect_t menu_shutdown;
} layout_t;

static wm_theme_t g_wt;
static wm_font_t  g_font;

static uint32_t *g_fb;
static uint32_t *g_scene;
static uint32_t *g_wall;
static uint32_t  g_w, g_h;
static uint32_t  g_fb_stride;
static uint32_t  g_display_generation;

static uint32_t *g_logo;
static uint32_t  g_logo_w, g_logo_h;

static account_t g_accounts[ACCOUNTS_MAX];
static uint32_t  g_count;

static struct {
    view_t   view;
    int32_t  focus;
    int32_t  sel;
    float    scroll_pos, scroll_target;
    uint64_t scroll_last_ms;
    uint64_t view_since_ms, power_since_ms;
    field_t  pw, name, npw, npw2;
    char     status[192];
    bool     status_error;
    bool     power_open;
    bool     shutdown_warned;
    uint32_t fails;
    uint64_t lock_until;
    int32_t  mx, my;
    bool     button_down;
    int32_t  pressed;
    int32_t  hot;
    char     clock[32];
} g;

static layout_t L;

static desktop_settings_t g_machine;

static uint32_t *g_shade;
static wm_rect_t g_shade_box;

static const theme_t *th(void) { return &g_wt.color; }

static float login_ease_out_cubic(float t);
static float login_anim_progress(uint64_t start_ms, uint32_t duration_ms, uint64_t now_ms);

static bool in_rect(wm_rect_t r, int32_t x, int32_t y)
{
    return r.w && r.h && x >= r.x && y >= r.y &&
           x < r.x + (int32_t)r.w && y < r.y + (int32_t)r.h;
}

static uint32_t radius_for(wm_rect_t r, uint32_t want)
{
    return wm_min_u32(want, wm_pill_radius(r.w, r.h));
}

static void field_clear(field_t *f)
{
    memset(f->buf, 0, sizeof(f->buf));
    f->len = 0u;
}

static void set_status(const char *text, bool error)
{
    snprintf(g.status, sizeof(g.status), "%s", text ? text : "");
    g.status_error = error;
}

static void text_at(wm_canvas_t *c, int32_t x, int32_t y, const char *s,
                    uint32_t color, float size, uint32_t max_w)
{
    if (g_font.loaded) wm_font_draw(&g_font, c, x, y, s, color, size, max_w);
}

static void heading_at(wm_canvas_t *c, int32_t x, int32_t y, const char *s, uint32_t max_w)
{
    if (g_font.loaded)
        wm_font_draw_weight(&g_font, c, x, y, s, th()->text, THEME_FONT_LARGE, max_w,
                            TEXT_WEIGHT_SEMIBOLD);
}

static void text_mid(wm_canvas_t *c, int32_t x, int32_t y, int32_t h,
                     const char *s, uint32_t color, float size, uint32_t max_w)
{
    text_at(c, x, y + (h - (int32_t)size) / 2, s, color, size, max_w);
}

static uint32_t text_w(const char *s, float size)
{
    return g_font.loaded ? wm_font_measure(&g_font, s, size) : 0u;
}

static void boxed(wm_canvas_t *c, wm_rect_t r, uint32_t radius,
                  uint32_t fill, uint32_t border, uint32_t bw)
{
    radius = radius_for(r, radius);
    wm_canvas_fill_rounded(c, r, radius, border);
    if (r.w <= bw * 2u || r.h <= bw * 2u) return;
    wm_rect_t in = { r.x + (int32_t)bw, r.y + (int32_t)bw, r.w - bw * 2u, r.h - bw * 2u };
    wm_canvas_fill_rounded(c, in, radius > bw ? radius - bw : 0u, fill);
}

static bool first_account(void) { return g_count == 0u; }

static void layout_taskbar(void)
{
    uint32_t dh = g_wt.dock_height < WM_PX(34u) ? WM_PX(34u) : g_wt.dock_height;
    if (dh > g_h) dh = g_h;
    L.dock = (wm_rect_t){ 0, (int32_t)(g_h - dh), g_w, dh };

    uint32_t square = dh > (uint32_t)TB_PAD * 2u ? dh - (uint32_t)TB_PAD * 2u : 0u;
    L.logo = (wm_rect_t){ TB_PAD, L.dock.y + TB_PAD, square, square };

    char date[32];
    const char *time_part = g.clock;
    snprintf(date, sizeof(date), "%s", g.clock);
    char *space = strchr(date, ' ');
    if (space) {
        *space = '\0';
        time_part = g.clock + (space - date) + 1;
    } else {
        date[0] = '\0';
    }
    uint32_t tw = wm_max_u32(text_w(time_part, TB_CLOCK_FONT), text_w(date, TB_CLOCK_FONT));
    uint32_t cw = (tw ? tw : WM_PX(80u)) + (uint32_t)TB_CLOCK_PAD * 2u;
    L.clock = (wm_rect_t){ (int32_t)g_w - (int32_t)cw - TB_CLOCK_MARGIN, L.dock.y, cw, dh };

    L.power = (wm_rect_t){ L.clock.x - (int32_t)TB_TRAY_ICON_W - 2, L.dock.y + TB_PAD,
                           TB_TRAY_ICON_W, square };
    L.keyboard = (wm_rect_t){ L.power.x - (int32_t)TB_TRAY_ICON_W - 2, L.power.y,
                              TB_TRAY_ICON_W, square };

    uint32_t mh = POWER_ROW_H * 2u + WM_PX(16u);
    int32_t mx = L.power.x + (int32_t)L.power.w - (int32_t)POWER_MENU_W;
    if (mx < WM_PX(8)) mx = WM_PX(8);
    L.menu = (wm_rect_t){ mx, L.dock.y - (int32_t)mh - WM_PX(8), POWER_MENU_W, mh };
    L.menu_restart  = (wm_rect_t){ mx + WM_PX(8), L.menu.y + WM_PX(8), POWER_MENU_W - WM_PX(16u), POWER_ROW_H };
    L.menu_shutdown = (wm_rect_t){ mx + WM_PX(8), L.menu.y + WM_PX(8) + (int32_t)POWER_ROW_H,
                                   POWER_MENU_W - WM_PX(16u), POWER_ROW_H };
    if (g.power_open) {
        const float pe = login_ease_out_cubic(
            login_anim_progress(g.power_since_ms, 180u, get_uptime_ms()));
        const int32_t dy = (int32_t)((1.0f - pe) * (float)WM_PX(8) + 0.5f);
        L.menu.y += dy;
        L.menu_restart.y += dy;
        L.menu_shutdown.y += dy;
    }
}

static void layout_window(void)
{
    uint32_t title_h = g_wt.title_height;
    int32_t x0 = PAD, w0 = (int32_t)WINDOW_W - PAD * 2;
    int32_t y = (int32_t)title_h + 1 + WM_PX(18);

    if (g.view == VIEW_SIGNIN) {
        L.y_heading = y;
        y += LABEL_H + WM_PX(6);
        L.rows = g_count < LIST_ROWS_MAX ? g_count : LIST_ROWS_MAX;
        if (L.rows == 0u) L.rows = 1u;
        uint32_t lh = L.rows * (uint32_t)ROW_H + (uint32_t)LIST_PAD * 2u;
        L.list = (wm_rect_t){ x0, y, (uint32_t)w0, lh };
        y += (int32_t)lh + WM_PX(16);
        L.y_pw_label = y;
        y += LABEL_H;
        L.pw = (wm_rect_t){ x0, y, (uint32_t)w0, (uint32_t)CTRL_H };
        y += CTRL_H + WM_PX(8);
        L.y_status = y;
        y += WM_PX(18) + WM_PX(14);
        L.btn_new = (wm_rect_t){ x0, y, WM_PX(156u), (uint32_t)CTRL_H };
        L.btn_signin = (wm_rect_t){ x0 + w0 - WM_PX(124), y, WM_PX(124u), (uint32_t)CTRL_H };
        y += CTRL_H + PAD;
    } else {
        L.y_heading = y;
        if (first_account()) {
            y += WM_PX(26);
            L.y_subheading = y;
            y += LABEL_H + WM_PX(12);
        } else {
            L.y_subheading = -1;
            y += LABEL_H + WM_PX(12);
        }
        L.y_name_label = y;
        y += LABEL_H;
        L.name = (wm_rect_t){ x0, y, (uint32_t)w0, (uint32_t)CTRL_H };
        y += CTRL_H + WM_PX(4);
        L.y_name_hint = y;
        y += WM_PX(18) + WM_PX(10);
        L.y_npw_label = y;
        y += LABEL_H;
        L.npw = (wm_rect_t){ x0, y, (uint32_t)w0, (uint32_t)CTRL_H };
        y += CTRL_H + WM_PX(10);
        L.y_npw2_label = y;
        y += LABEL_H;
        L.npw2 = (wm_rect_t){ x0, y, (uint32_t)w0, (uint32_t)CTRL_H };
        y += CTRL_H + WM_PX(8);
        L.y_status = y;
        y += WM_PX(18) + WM_PX(14);
        L.btn_create = (wm_rect_t){ x0 + w0 - WM_PX(176), y, WM_PX(176u), (uint32_t)CTRL_H };
        L.btn_cancel = first_account() ? (wm_rect_t){ 0, 0, 0u, 0u }
                                       : (wm_rect_t){ L.btn_create.x - WM_PX(8) - WM_PX(112), y, WM_PX(112u), (uint32_t)CTRL_H };
        y += CTRL_H + PAD;
    }

    uint32_t fh = (uint32_t)y;
    int32_t work_h = L.dock.y;
    int32_t fx = ((int32_t)g_w - (int32_t)WINDOW_W) / 2;
    int32_t fy = (work_h - (int32_t)fh) / 2;
    if (fy < WM_PX(8)) fy = WM_PX(8);
    {
        const float ve = login_ease_out_cubic(
            login_anim_progress(g.view_since_ms, 220u, get_uptime_ms()));
        int32_t dy = (int32_t)((1.0f - ve) * (float)WM_PX(14) + 0.5f);
        const int32_t room = L.dock.y - WM_PX(4) - (fy + (int32_t)fh);
        if (dy > room) dy = room > 0 ? room : 0;
        fy += dy;
    }
    L.frame = (wm_rect_t){ fx, fy, WINDOW_W, fh };

    wm_rect_t *rects[] = { &L.list, &L.pw, &L.btn_new, &L.btn_signin, &L.name,
                           &L.npw, &L.npw2, &L.btn_cancel, &L.btn_create };
    for (size_t i = 0; i < sizeof(rects) / sizeof(rects[0]); ++i) {
        if (!rects[i]->w) continue;
        rects[i]->x += fx;
        rects[i]->y += fy;
    }
    int32_t *ys[] = { &L.y_heading, &L.y_subheading, &L.y_pw_label, &L.y_name_label,
                      &L.y_name_hint, &L.y_npw_label, &L.y_npw2_label, &L.y_status };
    for (size_t i = 0; i < sizeof(ys) / sizeof(ys[0]); ++i)
        if (*ys[i] >= 0) *ys[i] += fy;

    if (g.view == VIEW_CREATE && !first_account()) {
        int32_t right = fx + (int32_t)WINDOW_W - (int32_t)WM_TITLE_BUTTON_MARGIN;
        L.close = (wm_rect_t){ right - (int32_t)WM_TITLE_BUTTON_SIZE,
                               fy + ((int32_t)title_h - (int32_t)WM_TITLE_BUTTON_SIZE) / 2,
                               WM_TITLE_BUTTON_SIZE, WM_TITLE_BUTTON_SIZE };
    } else {
        L.close = (wm_rect_t){ 0, 0, 0u, 0u };
    }
}

static void layout(void)
{
    memset(&L, 0, sizeof(L));
    L.y_subheading = -1;
    layout_taskbar();
    layout_window();
}

static int32_t hit_test(int32_t x, int32_t y)
{
    if (g.power_open) {
        if (in_rect(L.menu_restart, x, y)) return C_RESTART;
        if (in_rect(L.menu_shutdown, x, y)) return C_SHUTDOWN;
    }
    if (in_rect(L.power, x, y)) return C_POWER;
    if (in_rect(L.keyboard, x, y)) return C_KEYBOARD;
    if (in_rect(L.close, x, y)) return C_CLOSE;
    if (g.view == VIEW_SIGNIN) {
        if (in_rect(L.list, x, y)) {
            int32_t row = (y - L.list.y - LIST_PAD) / ROW_H;
            const uint32_t first = g.scroll_pos > 0.0f ? (uint32_t)g.scroll_pos : 0u;
            if (row >= 0 && (uint32_t)row < L.rows + 1 &&
                first + (uint32_t)row < g_count)
                return C_ROW + (int32_t)(first + (uint32_t)row);
            return C_LIST;
        }
        if (in_rect(L.pw, x, y)) return C_PASSWORD;
        if (in_rect(L.btn_new, x, y)) return C_NEW;
        if (in_rect(L.btn_signin, x, y)) return C_SIGNIN;
    } else {
        if (in_rect(L.name, x, y)) return C_NAME;
        if (in_rect(L.npw, x, y)) return C_NEWPW;
        if (in_rect(L.npw2, x, y)) return C_NEWPW2;
        if (in_rect(L.btn_cancel, x, y)) return C_CANCEL;
        if (in_rect(L.btn_create, x, y)) return C_CREATE;
    }
    return C_NONE;
}

static wm_rect_t shadow_box(wm_rect_t r)
{
    uint32_t s = WM_SHADOW_POPUP;
    return (wm_rect_t){ r.x - (int32_t)s, r.y - (int32_t)s, r.w + s * 2u, r.h + s * 3u };
}

static void build_shade(void)
{
    g_shade_box = (wm_rect_t){ 0, 0, 0u, 0u };
    if (!g_wt.shadow_size) return;
    wm_rect_t box = wm_rect_intersection(shadow_box(L.frame), (wm_rect_t){ 0, 0, g_w, g_h });
    if (!box.w || !box.h) return;
    uint32_t *px = realloc(g_shade, (size_t)box.w * box.h * 4u);
    if (!px) return;
    g_shade = px;
    g_shade_box = box;

    wm_canvas_t c;
    wm_canvas_init(&c, px, box.w, box.h, box.w);
    if (g_wall) {
        for (uint32_t j = 0; j < box.h; ++j)
            memcpy(px + (size_t)j * box.w,
                   g_wall + (size_t)(uint32_t)(box.y + (int32_t)j) * g_w + (uint32_t)box.x,
                   (size_t)box.w * 4u);
    } else {
        wm_canvas_fill(&c, (wm_rect_t){ 0, 0, box.w, box.h }, th()->bg);
    }
    wm_rect_t frame = { L.frame.x - box.x, L.frame.y - box.y, L.frame.w, L.frame.h };
    wm_canvas_shadow(&c, frame, radius_for(L.frame, g_wt.corner_radius), WM_SHADOW_POPUP,
                     color_alpha(0xFF000000u, DECOR_SHADOW_PCT), 255u);
}

static void draw_wallpaper(wm_canvas_t *c)
{
    wm_rect_t r = c->clip;
    if (!r.w || !r.h) return;
    if (!g_wall) {
        wm_canvas_fill(c, r, th()->bg);
        return;
    }
    for (uint32_t j = 0; j < r.h; ++j) {
        size_t y = (size_t)(uint32_t)(r.y + (int32_t)j);
        memcpy(c->pixels + y * c->stride + (uint32_t)r.x,
               g_wall + y * g_w + (uint32_t)r.x, (size_t)r.w * 4u);
    }
}

static void draw_shadow(wm_canvas_t *c)
{
    if (!g_wt.shadow_size) return;
    wm_canvas_shadow(c, L.frame, radius_for(L.frame, g_wt.corner_radius), WM_SHADOW_POPUP,
                     color_alpha(0xFF000000u, DECOR_SHADOW_PCT), 255u);
}

static void draw_backdrop(wm_canvas_t *c)
{
    draw_wallpaper(c);
    wm_rect_t s = wm_rect_intersection(c->clip, g_shade_box);
    if (!g_shade || !s.w || !s.h) return;
    for (uint32_t j = 0; j < s.h; ++j) {
        int32_t y = s.y + (int32_t)j;
        memcpy(c->pixels + (size_t)(uint32_t)y * c->stride + (uint32_t)s.x,
               g_shade + (size_t)(uint32_t)(y - g_shade_box.y) * g_shade_box.w +
                   (uint32_t)(s.x - g_shade_box.x),
               (size_t)s.w * 4u);
    }
}

static void draw_frame(wm_canvas_t *c, const char *title)
{
    wm_rect_t frame = L.frame;
    uint32_t radius = radius_for(frame, g_wt.corner_radius);
    uint32_t title_h = g_wt.title_height;

    wm_canvas_fill_rounded(c, frame, radius, th()->border);
    wm_rect_t inner = { frame.x + 1, frame.y + 1, frame.w - 2u, frame.h - 2u };
    wm_canvas_fill_rounded(c, inner, radius > 0u ? radius - 1u : 0u, th()->surface);
    uint32_t top_r = radius > 0u ? radius - 1u : 0u;
    wm_canvas_fill_shape(c, (wm_rect_t){ frame.x + 1, frame.y + 1, frame.w - 2u, title_h },
                         top_r, top_r, 0u, 0u, th()->surface);
    wm_canvas_fill(c, (wm_rect_t){ frame.x + 1, frame.y + (int32_t)title_h, frame.w - 2u, 1u },
                   th()->border);

    int32_t iy = frame.y + 1 + (int32_t)((title_h - 1u - DECOR_ICON_SIZE) / 2u);
    wm_icon_draw(c, (wm_rect_t){ frame.x + WM_PX(9), iy, DECOR_ICON_SIZE, DECOR_ICON_SIZE },
                 WM_ICON_PERSON, th()->text_dim);
    float size = THEME_FONT_BODY;
    int32_t ty = frame.y + 1 + ((int32_t)title_h - 1 - (int32_t)size) / 2;
    text_at(c, frame.x + WM_PX(9) + (int32_t)DECOR_ICON_SIZE + WM_PX(8), ty, title, th()->text, size,
            frame.w - WM_PX(80u));

    if (L.close.w) {
        bool hover = g.hot == C_CLOSE;
        if (hover)
            wm_canvas_fill_rounded(c, L.close, wm_pill_radius(L.close.w, L.close.h),
                                   th()->accent);
        wm_icon_draw(c, (wm_rect_t){ L.close.x + (int32_t)(L.close.w - BTN_GLYPH) / 2,
                                     L.close.y + (int32_t)(L.close.h - BTN_GLYPH) / 2,
                                     BTN_GLYPH, BTN_GLYPH },
                     WM_ICON_CLOSE, hover ? th()->on_accent : th()->text_dim);
    }
}

static void draw_button(wm_canvas_t *c, wm_rect_t r, const char *label,
                        bool primary, int32_t id)
{
    if (!r.w) return;
    uint32_t fg = th()->text;
    if (primary) {
        wm_canvas_fill_rounded(c, r, radius_for(r, THEME_RADIUS), th()->accent);
        fg = th()->on_accent;
    } else {
        boxed(c, r, THEME_RADIUS, th()->surface, th()->border, 1u);
    }
    if (g.hot == id) {
        uint32_t layer = primary ? color_alpha(th()->on_accent, g.pressed == id ? 20u : 14u)
                                 : color_alpha(th()->text, g.pressed == id ? 14u : THEME_HOVER_PCT);
        wm_canvas_fill_rounded(c, r, radius_for(r, THEME_RADIUS), layer);
    }
    uint32_t tw = text_w(label, THEME_FONT_BODY);
    int32_t tx = r.x + ((int32_t)r.w - (int32_t)tw) / 2;
    if (tx < r.x + WM_PX(12)) tx = r.x + WM_PX(12);
    text_mid(c, tx, r.y, (int32_t)r.h, label, fg, THEME_FONT_BODY, r.w - WM_PX(24u));
}

static void draw_textbox(wm_canvas_t *c, wm_rect_t r, const field_t *f,
                         bool secret, int32_t id)
{
    bool focus = g.focus == id;
    boxed(c, r, THEME_RADIUS, th()->surface, focus ? th()->accent : th()->border,
          focus ? 2u : 1u);
    float px = THEME_FONT_BODY;
    int32_t ty = r.y + ((int32_t)r.h - (int32_t)px) / 2;
    int32_t tx = r.x + WM_PX(10);
    int32_t limit = r.x + (int32_t)r.w - WM_PX(12);
    int32_t caret = tx;
    if (secret) {
        int32_t cy = r.y + (int32_t)r.h / 2 - WM_PX(3);
        for (uint32_t i = 0; i < f->len && caret + WM_PX(7) < limit; ++i, caret += WM_PX(11))
            wm_canvas_fill_rounded(c, (wm_rect_t){ caret + 1, cy, WM_PX(7u), WM_PX(7u) }, WM_PX(3u), th()->text);
        if (f->len) caret += 2;
    } else {
        text_at(c, tx, ty, f->buf, th()->text, px, r.w - WM_PX(20u));
        caret = tx + (int32_t)text_w(f->buf, px);
        if (caret > limit) caret = limit;
    }
    if (focus)
        wm_canvas_fill(c, (wm_rect_t){ caret, ty - WM_PX(3), 2u, (uint32_t)px + WM_PX(6u) }, th()->accent);
}

static void draw_avatar(wm_canvas_t *c, wm_rect_t box, const char *name)
{
    wm_canvas_fill_rounded(c, box, wm_pill_radius(box.w, box.h), th()->accent);
    char initial[2] = { name[0], '\0' };
    if (initial[0] >= 'a' && initial[0] <= 'z') initial[0] = (char)(initial[0] - 'a' + 'A');
    uint32_t iw = text_w(initial, THEME_FONT_BODY);
    text_at(c, box.x + ((int32_t)box.w - (int32_t)iw) / 2,
            box.y + ((int32_t)box.h - (int32_t)THEME_FONT_BODY) / 2,
            initial, th()->on_accent, THEME_FONT_BODY, box.w);
}

static float login_ease_out_cubic(float t)
{
    if (t < 0.0f) t = 0.0f;
    if (t > 1.0f) t = 1.0f;
    const float inv = 1.0f - t;
    return 1.0f - inv * inv * inv;
}

static float login_anim_progress(uint64_t start_ms, uint32_t duration_ms, uint64_t now_ms)
{
    if (g_machine.reduce_motion || duration_ms == 0u) return 1.0f;
    if (now_ms <= start_ms) return 0.0f;
    const uint64_t elapsed = now_ms - start_ms;
    if (elapsed >= duration_ms) return 1.0f;
    return (float)elapsed / (float)duration_ms;
}

static bool list_scroll_step(uint64_t now_ms)
{
    float diff = g.scroll_target - g.scroll_pos;
    if (g_machine.reduce_motion) {
        if (diff == 0.0f) { g.scroll_last_ms = 0u; return false; }
        g.scroll_pos = g.scroll_target;
        g.scroll_last_ms = 0u;
        return true;
    }
    if (diff > -0.05f && diff < 0.05f) {
        if (diff == 0.0f) { g.scroll_last_ms = 0u; return false; }
        g.scroll_pos = g.scroll_target;
        g.scroll_last_ms = 0u;
        return true;
    }
    uint64_t dt = g.scroll_last_ms != 0u && now_ms > g.scroll_last_ms ?
        now_ms - g.scroll_last_ms : 16u;
    if (dt > 100u) dt = 100u;
    g.scroll_last_ms = now_ms;
    const float k = (float)dt / ((float)dt + 50.0f);
    g.scroll_pos += diff * k;
    return true;
}

static void draw_list(wm_canvas_t *c)
{
    wm_rect_t r = L.list;
    boxed(c, r, THEME_RADIUS, th()->surface,
          g.focus == C_LIST ? th()->accent : th()->border, 1u);
    const float pos = g.scroll_pos > 0.0f ? g.scroll_pos : 0.0f;
    const uint32_t first = (uint32_t)pos;
    const int32_t frac_px = (int32_t)((pos - (float)first) * (float)ROW_H + 0.5f);
    const wm_rect_t old_clip = c->clip;
    wm_canvas_set_clip(c, wm_rect_intersection(old_clip,
        (wm_rect_t){r.x + 1, r.y + 1, r.w - 2u, r.h - 2u}));
    for (uint32_t i = 0; i <= L.rows && first + i < g_count; ++i) {
        uint32_t idx = first + i;
        int32_t ry = r.y + LIST_PAD + (int32_t)i * ROW_H - frac_px;
        wm_rect_t row = { r.x + WM_PX(4), ry + 2, r.w - WM_PX(8u), (uint32_t)(ROW_H - WM_PX(4)) };
        if ((int32_t)idx == g.sel)
            wm_canvas_fill_rounded(c, row, THEME_RADIUS, th()->accent_soft);
        else if (g.hot == C_ROW + (int32_t)idx)
            wm_canvas_fill_rounded(c, row, THEME_RADIUS,
                                   color_alpha(th()->text, THEME_HOVER_PCT));
        draw_avatar(c, (wm_rect_t){ r.x + WM_PX(14), ry + (ROW_H - WM_PX(32)) / 2, WM_PX(32u), WM_PX(32u) },
                    g_accounts[idx].name);
        const bool signed_in = desks_find(g_accounts[idx].uid) != NULL;
        const char *mark = TR("サインイン中");
        const uint32_t mark_w = signed_in ? text_w(mark, THEME_FONT_SMALL) + WM_PX(14u) : 0u;
        text_mid(c, r.x + WM_PX(58), ry, ROW_H, g_accounts[idx].name, th()->text,
                 THEME_FONT_BODY, r.w - WM_PX(72u) - mark_w);
        if (signed_in) {
            text_mid(c, r.x + (int32_t)(r.w - mark_w), ry, ROW_H, mark, th()->text_dim,
                     THEME_FONT_SMALL, mark_w);
        }
    }
    c->clip = old_clip;
    if (g_count > L.rows) {
        int32_t track = (int32_t)r.h - 2 * LIST_PAD;
        int32_t bar = track * (int32_t)L.rows / (int32_t)g_count;
        if (bar < WM_PX(24)) bar = WM_PX(24);
        float frac = pos / (float)(g_count - L.rows);
        if (frac > 1.0f) frac = 1.0f;
        if (frac < 0.0f) frac = 0.0f;
        int32_t by = (int32_t)((float)(track - bar) * frac + 0.5f);
        wm_canvas_fill_rounded(c, (wm_rect_t){ r.x + (int32_t)r.w - WM_PX(8), r.y + LIST_PAD + by,
                                               WM_PX(4u), (uint32_t)bar }, 2u, th()->border);
    }
}

static void draw_status(wm_canvas_t *c)
{
    if (!g.status[0]) return;
    text_at(c, L.frame.x + PAD, L.y_status, g.status,
            g.status_error ? th()->danger : th()->text_dim, THEME_FONT_SMALL,
            L.frame.w - (uint32_t)PAD * 2u);
}

static void draw_signin(wm_canvas_t *c)
{
    int32_t x0 = L.frame.x + PAD;
    uint32_t w0 = L.frame.w - (uint32_t)PAD * 2u;
    draw_frame(c, TR("サインイン"));
    text_at(c, x0, L.y_heading, TR("ユーザーを選んでください"), th()->text,
            THEME_FONT_BODY, w0);
    draw_list(c);
    text_at(c, x0, L.y_pw_label, TR("パスワード"), th()->text_dim, THEME_FONT_SMALL, w0);
    draw_textbox(c, L.pw, &g.pw, true, C_PASSWORD);
    draw_status(c);
    draw_button(c, L.btn_new, TR("新しいユーザー…"), false, C_NEW);
    draw_button(c, L.btn_signin, TR("サインイン"), true, C_SIGNIN);
}

static void draw_create(wm_canvas_t *c)
{
    int32_t x0 = L.frame.x + PAD;
    uint32_t w0 = L.frame.w - (uint32_t)PAD * 2u;
    draw_frame(c, TR("ユーザーの作成"));
    if (first_account()) {
        heading_at(c, x0, L.y_heading, TR("ImplusOS へようこそ"), w0);
        text_at(c, x0, L.y_subheading,
                TR("このコンピューターを使うユーザーを作成してください。"),
                th()->text_dim, THEME_FONT_SMALL, w0);
    } else {
        text_at(c, x0, L.y_heading, TR("新しいユーザーを作成します。"), th()->text,
                THEME_FONT_BODY, w0);
    }
    text_at(c, x0, L.y_name_label, TR("ユーザー名"), th()->text_dim, THEME_FONT_SMALL, w0);
    draw_textbox(c, L.name, &g.name, false, C_NAME);
    char hint[96];
    if (g.name.len)
        snprintf(hint, sizeof(hint), TR("ファイルは %s/%s に保存されます"), "/home", g.name.buf);
    else
        snprintf(hint, sizeof(hint), TR("英小文字・数字・_・- で 32 文字まで"));
    text_at(c, x0, L.y_name_hint, hint, th()->text_dim, THEME_FONT_SMALL, w0);
    text_at(c, x0, L.y_npw_label, TR("パスワード"), th()->text_dim, THEME_FONT_SMALL, w0);
    draw_textbox(c, L.npw, &g.npw, true, C_NEWPW);
    text_at(c, x0, L.y_npw2_label, TR("パスワード（確認）"), th()->text_dim, THEME_FONT_SMALL, w0);
    draw_textbox(c, L.npw2, &g.npw2, true, C_NEWPW2);
    draw_status(c);
    draw_button(c, L.btn_cancel, TR("キャンセル"), false, C_CANCEL);
    draw_button(c, L.btn_create, TR("作成してサインイン"), true, C_CREATE);
}

static void draw_destination(wm_canvas_t *c, wm_rect_t box, bool active, bool hovered)
{
    if (!active && !hovered) return;
    uint32_t container = active ? th()->accent_soft
                                : color_mix(th()->surface, th()->text, THEME_HOVER_PCT);
    wm_canvas_fill_rounded(c, box, radius_for(box, g_wt.corner_radius), container);
}

static void draw_taskbar(wm_canvas_t *c)
{
    wm_rect_t dock = L.dock;
    wm_canvas_fill(c, dock, th()->surface);
    wm_canvas_fill(c, (wm_rect_t){ 0, dock.y, dock.w, 1u }, th()->border);

    uint32_t isz = WM_PX(24u);
    wm_rect_t ir = { L.logo.x + (int32_t)(L.logo.w - isz) / 2,
                     L.logo.y + (int32_t)(L.logo.h - isz) / 2, isz, isz };
    if (g_logo)
        wm_canvas_blit_scaled(c, ir, g_logo, g_logo_w, g_logo_h, 255u, THEME_RADIUS_SMALL);
    else
        wm_icon_draw(c, ir, WM_ICON_APPS, th()->text_dim);

    draw_destination(c, L.power, g.power_open, g.hot == C_POWER);
    wm_icon_draw(c, (wm_rect_t){ L.power.x + (int32_t)(L.power.w - TB_ICON_SZ) / 2,
                                 L.power.y + (int32_t)(L.power.h - TB_ICON_SZ) / 2,
                                 TB_ICON_SZ, TB_ICON_SZ },
                 WM_ICON_POWER, g.power_open ? th()->text : th()->text_dim);

    const char *layout_name = g_machine.keyboard == KEYMAP_JIS ? "JIS" : "US";
    draw_destination(c, L.keyboard, false, g.hot == C_KEYBOARD);
    text_mid(c, L.keyboard.x + ((int32_t)L.keyboard.w -
                                (int32_t)text_w(layout_name, TB_CLOCK_FONT)) / 2,
             L.keyboard.y, (int32_t)L.keyboard.h, layout_name, th()->text_dim,
             TB_CLOCK_FONT, L.keyboard.w);

    char date[32];
    snprintf(date, sizeof(date), "%s", g.clock);
    const char *time_part = g.clock;
    char *space = strchr(date, ' ');
    if (space) {
        *space = '\0';
        time_part = g.clock + (space - date) + 1;
    } else {
        date[0] = '\0';
    }
    float size = TB_CLOCK_FONT;
    int32_t line_h = (int32_t)size + WM_PX(4);
    int32_t lines = date[0] ? 2 : 1;
    int32_t block = line_h * (lines - 1) + (int32_t)size;
    int32_t ty = dock.y + 1 + ((int32_t)dock.h - 1 - block) / 2;
    int32_t right = L.clock.x + (int32_t)L.clock.w - TB_CLOCK_PAD;
    const char *rows[2] = { time_part, date };
    for (int32_t i = 0; i < lines; ++i) {
        int32_t tx = right - (int32_t)text_w(rows[i], size);
        if (tx < L.clock.x + 2) tx = L.clock.x + 2;
        text_at(c, tx, ty + i * line_h, rows[i], th()->text, size, L.clock.w);
    }
}

static void draw_power_menu(wm_canvas_t *c)
{
    if (!g.power_open) return;
    wm_canvas_popup_surface(c, L.menu, THEME_RADIUS, WM_SHADOW_POPUP,
                            THEME_SHADOW, 255u,
                            th()->border, th()->surface);
    struct { wm_rect_t r; int32_t id; wm_icon_kind_t icon; const char *label; uint32_t tint; }
    items[2] = {
        { L.menu_restart,  C_RESTART,  WM_ICON_RESTART, TR("再起動"),       th()->text_dim },
        { L.menu_shutdown, C_SHUTDOWN, WM_ICON_POWER,   TR("シャットダウン"), th()->text_dim },
    };
    for (size_t i = 0; i < 2u; ++i) {
        if (g.hot == items[i].id)
            wm_canvas_fill_rounded(c, items[i].r, THEME_RADIUS_SMALL, th()->accent_soft);
        wm_icon_draw(c, (wm_rect_t){ items[i].r.x + WM_PX(10),
                                     items[i].r.y + (int32_t)(items[i].r.h - WM_PX(20u)) / 2,
                                     WM_PX(20u), WM_PX(20u) },
                     items[i].icon, items[i].tint);
        text_mid(c, items[i].r.x + WM_PX(42), items[i].r.y, (int32_t)items[i].r.h,
                 items[i].label, th()->text, THEME_FONT_BODY, items[i].r.w - WM_PX(50u));
    }
}

static void draw_window(wm_canvas_t *c)
{
    if (g.view == VIEW_SIGNIN) draw_signin(c);
    else draw_create(c);
}

static void render_rect(uint32_t *pixels, uint32_t stride, wm_rect_t r)
{
    wm_canvas_t c;
    wm_canvas_init(&c, pixels, g_w, g_h, stride);
    wm_canvas_set_clip(&c, r);
    draw_backdrop(&c);
    draw_window(&c);
    draw_taskbar(&c);
    draw_power_menu(&c);
}

#define CURSOR_BOX WM_PX(32u)
#define CURSOR_PAD 2

static void draw_cursor_layer(wm_canvas_t *c)
{
    wm_icon_draw_cursor(c, CURSOR_PAD, CURSOR_PAD, WM_CURSOR_DEFAULT, 0xFFFFFFFFu, 0xFF000000u);
}

static wm_rect_t cursor_rect(int32_t x, int32_t y)
{
    wm_rect_t r = { x - CURSOR_PAD, y - CURSOR_PAD, CURSOR_BOX, CURSOR_BOX };
    return wm_rect_intersection(r, (wm_rect_t){ 0, 0, g_w, g_h });
}

static void draw_cursor_fb(void)
{
    wm_canvas_t c;
    wm_canvas_init(&c, g_fb, g_w, g_h, g_fb_stride);
    wm_icon_draw_cursor(&c, g.mx, g.my, WM_CURSOR_DEFAULT, 0xFFFFFFFFu, 0xFF000000u);
}

static void copy_scene_to_fb(wm_rect_t r)
{
    for (uint32_t j = 0; j < r.h; ++j) {
        const size_t y = (size_t)(uint32_t)(r.y + (int32_t)j);
        memcpy(g_fb + y * g_fb_stride + (uint32_t)r.x,
               g_scene + y * g_w + (uint32_t)r.x, (size_t)r.w * 4u);
    }
}

static void present_all(void)
{
    copy_scene_to_fb((wm_rect_t){ 0, 0, g_w, g_h });
    draw_cursor_fb();
    draw_present();
}

static void present_rects(const wm_rect_t *damage, uint32_t count,
                          int32_t old_x, int32_t old_y)
{
    wm_rect_t rects[WM_MAX_DAMAGE_RECTS + 2u];
    uint32_t n = 0u;
    for (uint32_t i = 0; i < count && n < WM_MAX_DAMAGE_RECTS; ++i) rects[n++] = damage[i];
    rects[n++] = cursor_rect(old_x, old_y);
    rects[n++] = cursor_rect(g.mx, g.my);
    for (uint32_t i = 0; i < n; ++i) copy_scene_to_fb(rects[i]);
    draw_cursor_fb();
    display_rect_t out[WM_MAX_DAMAGE_RECTS + 2u];
    uint32_t k = 0u;
    for (uint32_t i = 0; i < n; ++i) {
        if (!rects[i].w || !rects[i].h) continue;
        out[k++] = (display_rect_t){ rects[i].x, rects[i].y, rects[i].w, rects[i].h };
    }
    if (k) draw_present_rects(out, k);
}

typedef struct {
    view_t    view;
    wm_rect_t frame;
    int32_t   focus, sel, hot, pressed;
    float     scroll;
    uint32_t  count;
    field_t   pw, name, npw, npw2;
    char      status[192];
    bool      status_error;
} window_look_t;

typedef struct {
    wm_rect_t power, clock;
    char      text[32];
    bool      open;
    int32_t   hot;
    keymap_layout_t keyboard;
} taskbar_look_t;

typedef struct {
    wm_rect_t menu;
    int32_t   hot;
    bool      open;
} menu_look_t;

static window_look_t  g_shown_window;
static taskbar_look_t g_shown_taskbar;
static menu_look_t    g_shown_menu;
static bool           g_shown;

static bool window_control(int32_t id)
{
    return (id >= C_CLOSE && id <= C_CREATE) || id >= C_ROW;
}

static void look_window(window_look_t *w)
{
    memset(w, 0, sizeof(*w));
    w->view = g.view;
    w->frame = L.frame;
    w->focus = g.focus;
    w->sel = g.sel;
    w->hot = window_control(g.hot) ? g.hot : C_NONE;
    w->pressed = window_control(g.pressed) ? g.pressed : C_NONE;
    w->scroll = g.scroll_pos;
    w->count = g_count;
    w->pw = g.pw;
    w->name = g.name;
    w->npw = g.npw;
    w->npw2 = g.npw2;
    memcpy(w->status, g.status, sizeof(w->status));
    w->status_error = g.status_error;
}

static void look_taskbar(taskbar_look_t *t)
{
    memset(t, 0, sizeof(*t));
    t->power = L.power;
    t->clock = L.clock;
    memcpy(t->text, g.clock, sizeof(t->text));
    t->open = g.power_open;
    t->hot = g.hot == C_POWER || g.hot == C_KEYBOARD ? g.hot : C_NONE;
    t->keyboard = g_machine.keyboard;
}

static void look_menu(menu_look_t *m)
{
    memset(m, 0, sizeof(*m));
    m->menu = L.menu;
    m->hot = (g.hot == C_RESTART || g.hot == C_SHUTDOWN) ? g.hot : C_NONE;
    m->open = g.power_open;
}

static bool refresh_layers(const window_look_t *w, const taskbar_look_t *t,
                           const menu_look_t *m)
{
    wm_rect_t screen = { 0, 0, g_w, g_h };
    wm_rect_t cursor = { 0, 0, CURSOR_BOX, CURSOR_BOX };
    if (!g_shown && (!layers_paint(LAYER_WALLPAPER, screen, draw_wallpaper) ||
                     !layers_paint(LAYER_CURSOR, cursor, draw_cursor_layer)))
        return false;
    if (!g_shown || memcmp(&w->frame, &g_shown_window.frame, sizeof(w->frame)) != 0) {
        if (!layers_paint(LAYER_SHADOW, shadow_box(L.frame), draw_shadow)) return false;
    }
    if (!g_shown || memcmp(w, &g_shown_window, sizeof(*w)) != 0) {
        if (!layers_paint(LAYER_WINDOW, L.frame, draw_window)) return false;
    }
    if (!g_shown || memcmp(t, &g_shown_taskbar, sizeof(*t)) != 0) {
        if (!layers_paint(LAYER_TASKBAR, L.dock, draw_taskbar)) return false;
    }
    if (!m->open) {
        layers_hide(LAYER_MENU);
    } else if (!g_shown || memcmp(m, &g_shown_menu, sizeof(*m)) != 0) {
        if (!layers_paint(LAYER_MENU, shadow_box(L.menu), draw_power_menu)) return false;
    }
    layers_move(LAYER_CURSOR, g.mx - CURSOR_PAD, g.my - CURSOR_PAD);
    return layers_present();
}

static void refresh(int32_t old_x, int32_t old_y)
{
    layout();
    g.hot = hit_test(g.mx, g.my);

    window_look_t  w;
    taskbar_look_t t;
    menu_look_t    m;
    look_window(&w);
    look_taskbar(&t);
    look_menu(&m);

    if (layers_active()) {
        if (refresh_layers(&w, &t, &m)) {
            g_shown_window = w;
            g_shown_taskbar = t;
            g_shown_menu = m;
            g_shown = true;
            return;
        }
        layers_close();
        g_shown = false;
    }
    if (!g_scene) {
        g_scene = malloc((size_t)g_w * g_h * 4u);
        if (!g_scene) return;
    }

    wm_rect_t screen = { 0, 0, g_w, g_h };
    wm_region_t damage;
    wm_region_reset(&damage);
    if (!g_shown) {
        build_shade();
        wm_region_add_full(&damage);
    } else {
        if (memcmp(&w, &g_shown_window, sizeof(w)) != 0) {
            if (memcmp(&w.frame, &g_shown_window.frame, sizeof(w.frame)) != 0) {

                wm_region_add(&damage, shadow_box(g_shown_window.frame), screen);
                build_shade();
                wm_region_add(&damage, shadow_box(w.frame), screen);
            } else {
                wm_region_add(&damage, w.frame, screen);
            }
        }
        if (memcmp(&t, &g_shown_taskbar, sizeof(t)) != 0)
            wm_region_add(&damage, L.dock, screen);
        if (memcmp(&m, &g_shown_menu, sizeof(m)) != 0) {
            if (g_shown_menu.open) wm_region_add(&damage, shadow_box(g_shown_menu.menu), screen);
            if (m.open) wm_region_add(&damage, shadow_box(m.menu), screen);
        }
    }
    g_shown_window = w;
    g_shown_taskbar = t;
    g_shown_menu = m;
    g_shown = true;

    if (damage.full) {
        render_rect(g_scene, g_w, screen);
        present_all();
    } else if (damage.count) {
        for (uint32_t i = 0; i < damage.count; ++i) render_rect(g_scene, g_w, damage.rects[i]);
        present_rects(damage.rects, damage.count, old_x, old_y);
    } else if (old_x != g.mx || old_y != g.my) {
        present_rects(NULL, 0u, old_x, old_y);
    }
}

static void show_create(void);
static void show_signin(void);
static void forget_keys(void);

static void leave_gpu(void)
{
    if (!layers_active()) return;
    build_shade();
    render_rect(g_fb, g_fb_stride, (wm_rect_t){ 0, 0, g_w, g_h });
    draw_cursor_fb();
    layers_close();
    g_shown = false;
}

static bool open_display(void);
static void load_wallpaper(void);

static void return_to_signin(const char *name)
{
    desks_take_screen();
    const uint32_t old_w = g_w, old_h = g_h;
    (void)settings_load_machine(&g_machine);
    wm_scale_set(g_machine.scale);
    language_set(g_machine.language);
    wm_theme_set_defaults(&g_wt);
    (void)wm_theme_load(&g_wt, THEME_SHIPPED);
    (void)wm_theme_load(&g_wt, THEME_USER);
    if (open_display() && (g_w != old_w || g_h != old_h)) {
        free(g_scene);
        g_scene = NULL;
        load_wallpaper();
    }
    g_count = accounts_load(g_accounts, ACCOUNTS_MAX);
    g.sel = g_count ? 0 : -1;
    for (uint32_t i = 0; i < g_count; ++i)
        if (strcmp(g_accounts[i].name, name) == 0) g.sel = (int32_t)i;
    g.scroll_pos = g.scroll_target = 0.0f;
    g.scroll_last_ms = 0u;
    g.fails = 0u;
    g.lock_until = 0u;
    g.pressed = C_NONE;
    g.button_down = false;
    if (g_count) show_signin();
    else show_create();
    g_shown = false;
    (void)layers_open(g_w, g_h);
    input_keyboard_event_t key;
    while (input_read_keyboard(&key) > 0) { }
    input_mouse_event_t mouse;
    while (input_read_mouse(&mouse) > 0) { }
    forget_keys();
    g.shutdown_warned = false;
}

static void start_session(const account_t *account)
{
    const account_t wanted = *account;
    leave_gpu();
    if (desks_find(wanted.uid) != NULL ? desks_resume(wanted.uid)
                                       : desks_start(&wanted, g_accounts, g_count)) return;
    return_to_signin(wanted.name);
    set_status(TR("デスクトップを起動できませんでした。"), true);
}

static bool follow_desks(void)
{
    account_t who;
    const desks_event_t event = desks_poll(&who);
    if (event == DESKS_LEFT) {
        return_to_signin(who.name);
    } else if (event == DESKS_ENDED) {
        return_to_signin(who.name);
        set_status(TR("サインアウトしています…"), false);
        refresh(g.mx, g.my);
        desks_finish(who.uid);
        set_status("", false);
    }
    if (!desks_any_shown()) return false;
    sleep_ms(event == DESKS_STARTING ? DESK_START_POLL_MS : DESK_POLL_MS);
    return true;
}

static const account_t *find_account(const char *name)
{
    for (uint32_t i = 0; i < g_count; ++i)
        if (strcmp(g_accounts[i].name, name) == 0) return &g_accounts[i];
    return NULL;
}

static void begin(const account_t *account)
{
    g.power_open = false;
    set_status(TR("サインインしています…"), false);
    refresh(g.mx, g.my);
    start_session(account);
}

static bool read_small_file(const char *path, char *out, size_t out_sz)
{
    file_stat_t st;
    if (file_stat(path, &st) < 0 || !st.exists || st.is_dir || st.size == 0 ||
        st.size >= out_sz)
        return false;
    int32_t fd = file_open(path, 0);
    if (fd < 0) return false;
    int64_t n = file_read(fd, out, out_sz - 1);
    file_close(fd);
    if (n <= 0) return false;
    out[n] = '\0';
    return true;
}

static void try_autologin(void)
{
    char raw[192];
    if (!read_small_file(AUTOLOGIN_FILE, raw, sizeof(raw)) &&
        !read_small_file(AUTOLOGIN_SEED, raw, sizeof(raw)))
        return;

    char *line = raw;
    for (;;) {
        while (*line == '\n' || *line == '\r' || *line == ' ') ++line;
        if (*line != '#') break;
        char *nl = strchr(line, '\n');
        if (!nl) return;
        line = nl + 1;
    }
    char *end = strchr(line, '\n');
    if (end) *end = '\0';
    size_t n = strlen(line);
    while (n > 0 && (line[n - 1] == '\r' || line[n - 1] == ' ')) line[--n] = '\0';
    if (!line[0]) return;

    char name[64], pass[128];
    char *colon = strchr(line, ':');
    if (colon) {
        size_t nl = (size_t)(colon - line);
        if (nl == 0 || nl >= sizeof(name)) return;
        memcpy(name, line, nl);
        name[nl] = '\0';
        snprintf(pass, sizeof(pass), "%s", colon + 1);
    } else {
        snprintf(name, sizeof(name), "%s", line);
        pass[0] = '\0';
    }

    const account_t *a = find_account(name);
    if (a) {
        if (pass[0] && !accounts_verify(name, pass)) return;
    } else {
        if (!pass[0] || accounts_check_name(name, g_accounts, g_count) != NULL ||
            !accounts_create(name, pass))
            return;
        g_count = accounts_load(g_accounts, ACCOUNTS_MAX);
        a = find_account(name);
        if (!a) return;
    }
    begin(a);
}

static void show_create(void)
{
    g.view = VIEW_CREATE;
    g.view_since_ms = get_uptime_ms();
    g.focus = C_NAME;
    field_clear(&g.name);
    field_clear(&g.npw);
    field_clear(&g.npw2);
    set_status("", false);
}

static void show_signin(void)
{
    g.view = VIEW_SIGNIN;
    g.view_since_ms = get_uptime_ms();
    g.focus = C_PASSWORD;
    field_clear(&g.pw);
    set_status("", false);
}

static void select_account(int32_t idx)
{
    if (g_count == 0u) return;
    if (idx < 0) idx = 0;
    if (idx >= (int32_t)g_count) idx = (int32_t)g_count - 1;
    if (idx != g.sel) {
        g.sel = idx;
        field_clear(&g.pw);
        g.fails = 0u;
        g.lock_until = 0u;
        set_status("", false);
    }
    uint32_t rows = g_count < LIST_ROWS_MAX ? g_count : LIST_ROWS_MAX;
    if ((float)idx < g.scroll_target) g.scroll_target = (float)idx;
    if ((float)idx >= g.scroll_target + (float)rows)
        g.scroll_target = (float)idx - (float)rows + 1.0f;
    const float max_top = g_count > rows ? (float)(g_count - rows) : 0.0f;
    if (g.scroll_target > max_top) g.scroll_target = max_top;
    if (g.scroll_target < 0.0f) g.scroll_target = 0.0f;
}

static void do_signin(void)
{
    if (g.sel < 0 || (uint32_t)g.sel >= g_count) return;
    uint64_t now = get_uptime_ms();
    if (now < g.lock_until) {
        char msg[128];
        snprintf(msg, sizeof(msg), TR("%u 秒待ってからやり直してください。"),
                 (unsigned)((g.lock_until - now + 999u) / 1000u));
        set_status(msg, true);
        return;
    }
    const account_t *a = &g_accounts[g.sel];
    if (accounts_verify(a->name, g.pw.buf)) {
        field_clear(&g.pw);
        begin(a);
        return;
    }
    g.fails++;
    uint32_t secs = 1u << (g.fails < 5u ? g.fails : 5u);
    g.lock_until = get_uptime_ms() + (uint64_t)secs * 1000u;
    char msg[128];
    snprintf(msg, sizeof(msg), TR("パスワードが違います。%u 秒後にやり直せます。"), secs);
    set_status(msg, true);
    field_clear(&g.pw);
    g.focus = C_PASSWORD;
}

static void do_create(void)
{
    const char *why = accounts_check_name(g.name.buf, g_accounts, g_count);
    if (why) {
        set_status(why, true);
        g.focus = C_NAME;
        return;
    }
    if (g.npw.len == 0u) {
        set_status(TR("パスワードを入力してください。"), true);
        g.focus = C_NEWPW;
        return;
    }
    if (strcmp(g.npw.buf, g.npw2.buf) != 0) {
        set_status(TR("パスワードが一致しません。"), true);
        field_clear(&g.npw2);
        g.focus = C_NEWPW2;
        return;
    }
    set_status(TR("ユーザーを作成しています…"), false);
    refresh(g.mx, g.my);
    if (!accounts_create(g.name.buf, g.npw.buf)) {
        set_status(TR("ユーザーを保存できませんでした。"), true);
        return;
    }
    field_clear(&g.npw);
    field_clear(&g.npw2);
    g_count = accounts_load(g_accounts, ACCOUNTS_MAX);
    const account_t *a = find_account(g.name.buf);
    if (!a) {
        set_status(TR("ユーザーを保存できませんでした。"), true);
        return;
    }
    begin(a);
}

static bool may_shut_down(void)
{
    if (desks_count() == 0u || g.shutdown_warned) return true;
    g.shutdown_warned = true;
    set_status(TR("サインインしたままの人がいます。もう一度選ぶと終了します。"), true);
    return false;
}

static void activate(int32_t id)
{
    switch (id) {
    case C_POWER:
        g.power_open = !g.power_open;
        if (g.power_open) g.power_since_ms = get_uptime_ms();
        break;
    case C_KEYBOARD:
        g_machine.keyboard = g_machine.keyboard == KEYMAP_JIS ? KEYMAP_US : KEYMAP_JIS;
        (void)settings_save_machine(&g_machine);
        break;
    case C_RESTART:  if (may_shut_down()) system_reboot(); break;
    case C_SHUTDOWN: if (may_shut_down()) system_shutdown(); break;
    case C_NEW:      show_create(); break;
    case C_SIGNIN:   do_signin(); break;
    case C_CREATE:   do_create(); break;
    case C_CANCEL:
    case C_CLOSE:    if (!first_account()) show_signin(); break;
    default: break;
    }
}

static field_t *focused_field(void)
{
    switch (g.focus) {
    case C_PASSWORD: return &g.pw;
    case C_NAME:     return &g.name;
    case C_NEWPW:    return &g.npw;
    case C_NEWPW2:   return &g.npw2;
    default:         return NULL;
    }
}

static void field_type(field_t *f, char ch)
{
    if (f == &g.name) {

        if (ch >= 'A' && ch <= 'Z') ch = (char)(ch - 'A' + 'a');
        bool ok = (ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9') ||
                  ch == '_' || ch == '-';
        if (!ok || f->len >= ACCOUNT_NAME_MAX) return;
    }
    if (f->len + 1u >= sizeof(f->buf)) return;
    f->buf[f->len++] = ch;
    f->buf[f->len] = '\0';
}

static void field_backspace(field_t *f)
{
    if (f->len) f->buf[--f->len] = '\0';
}

#define KEY_WORDS (65536u / 64u)
static uint64_t g_key_down[KEY_WORDS];

static void forget_keys(void)
{
    memset(g_key_down, 0, sizeof(g_key_down));
}

static bool key_edge(uint16_t kc, bool pressed)
{
    uint64_t m = 1ULL << (kc & 63u);
    bool was = (g_key_down[kc >> 6] & m) != 0;
    if (pressed) g_key_down[kc >> 6] |= m;
    else g_key_down[kc >> 6] &= ~m;
    return pressed && !was;
}

static void focus_cycle(bool back)
{
    static const int32_t signin[] = { C_LIST, C_PASSWORD };
    static const int32_t create[] = { C_NAME, C_NEWPW, C_NEWPW2 };
    const int32_t *ring = g.view == VIEW_SIGNIN ? signin : create;
    int32_t n = g.view == VIEW_SIGNIN ? 2 : 3;
    int32_t at = 0;
    for (int32_t i = 0; i < n; ++i)
        if (ring[i] == g.focus) at = i;
    at = (at + (back ? n - 1 : 1)) % n;
    g.focus = ring[at];
}

static void on_key(const input_keyboard_event_t *ev)
{
    bool enter = ev->ascii == '\r' || ev->ascii == '\n' || ev->keycode == KEY_ENTER;
    bool esc = ev->ascii == 27 || ev->keycode == KEY_ESC;
    bool tab = ev->ascii == '\t' || ev->keycode == KEY_TAB;
    bool back = ev->ascii == 8 || ev->ascii == 127 || ev->keycode == KEY_BACKSPACE;
    bool shift = (ev->modifiers & INPUT_KBD_MOD_SHIFT) != 0u;

    if (g.power_open) {
        if (esc) g.power_open = false;
        return;
    }
    if (tab) {
        focus_cycle(shift);
        return;
    }

    if (g.view == VIEW_SIGNIN) {
        if (ev->keycode == KEY_UP) {
            select_account(g.sel - 1);
            return;
        }
        if (ev->keycode == KEY_DOWN) {
            select_account(g.sel + 1);
            return;
        }
        if (g.focus == C_LIST) {
            if (enter) {
                g.focus = C_PASSWORD;
                return;
            }

            if (!(ev->ascii >= 32 && ev->ascii < 127) && !back) return;
            g.focus = C_PASSWORD;
        }
        if (enter) {
            do_signin();
            return;
        }
        if (esc) {
            field_clear(&g.pw);
            return;
        }
    } else {
        if (esc) {
            if (!first_account()) show_signin();
            return;
        }
        if (enter) {
            if (g.focus == C_NAME) g.focus = C_NEWPW;
            else if (g.focus == C_NEWPW) g.focus = C_NEWPW2;
            else do_create();
            return;
        }
    }

    field_t *f = focused_field();
    if (!f) return;
    if (back) field_backspace(f);
    else if (ev->ascii >= 32 && ev->ascii < 127) field_type(f, (char)ev->ascii);
    if (g.view == VIEW_CREATE && g.status_error) set_status("", false);
}

static void on_press(void)
{
    layout();
    int32_t id = hit_test(g.mx, g.my);
    g.pressed = id;
    if (g.power_open && id != C_POWER && id != C_RESTART && id != C_SHUTDOWN) {
        g.power_open = false;
        g.pressed = C_NONE;
        return;
    }
    if (id >= C_ROW) {
        select_account(id - C_ROW);
        g.focus = C_PASSWORD;
    } else if (id == C_LIST) {
        g.focus = C_LIST;
    } else if (id == C_PASSWORD || id == C_NAME || id == C_NEWPW || id == C_NEWPW2) {
        g.focus = id;
    }
}

static void on_release(void)
{
    layout();
    int32_t id = hit_test(g.mx, g.my);
    int32_t was = g.pressed;
    g.pressed = C_NONE;
    if (id == was && id != C_NONE && id < C_ROW) activate(id);
}

static void on_wheel(int32_t delta)
{
    layout();
    if (g.view != VIEW_SIGNIN || g_count <= L.rows || !in_rect(L.list, g.mx, g.my)) return;
    float top = g.scroll_target + (delta > 0 ? -1.0f : 1.0f);
    const float max = (float)(g_count - L.rows);
    if (top < 0.0f) top = 0.0f;
    if (top > max) top = max;
    g.scroll_target = top;
}

static bool poll_mouse(void)
{
    bool moved = false;
    input_mouse_event_t ev;
    while (input_read_mouse(&ev) > 0) {
        int32_t x = g.mx, y = g.my;
        if ((ev.flags & INPUT_MOUSE_FLAG_ABSOLUTE) != 0u) {
            x = (int32_t)(((int64_t)ev.x * (int64_t)(g_w - 1u)) / (int64_t)INPUT_MOUSE_ABS_MAX);
            y = (int32_t)(((int64_t)ev.y * (int64_t)(g_h - 1u)) / (int64_t)INPUT_MOUSE_ABS_MAX);
        } else {
            x += (int32_t)(int16_t)ev.x;
            y += (int32_t)(int16_t)ev.y;
        }
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x > (int32_t)g_w - 1) x = (int32_t)g_w - 1;
        if (y > (int32_t)g_h - 1) y = (int32_t)g_h - 1;
        if (x != g.mx || y != g.my) moved = true;
        g.mx = x;
        g.my = y;

        bool down = (ev.buttons & INPUT_MOUSE_BTN_LEFT) != 0u;
        if (down && !g.button_down) on_press();
        if (!down && g.button_down) on_release();
        g.button_down = down;
        if (ev.wheel) on_wheel(ev.wheel);
    }
    return moved;
}

static bool update_clock(void)
{

    static uint64_t last_ms;
    uint64_t now = get_uptime_ms();
    if (g.clock[0] && now - last_ms < 250u) return false;
    last_ms = now;
    rtc_time_t t;
    if (sys_get_rtc_time(&t) < 0) return false;
    char next[32];
    struct tm utc, local;
    memset(&utc, 0, sizeof(utc));
    utc.tm_year = (int)t.year - 1900;
    utc.tm_mon = (int)t.month - 1;
    utc.tm_mday = (int)t.day;
    utc.tm_hour = (int)t.hour;
    utc.tm_min = (int)t.minute;
    utc.tm_sec = (int)t.second;
    if (!timezone_local(settings_timezone_rule(&g_machine), mktime(&utc), &local)) return false;
    snprintf(next, sizeof(next), "%04d/%02d/%02d %02d:%02d:%02d",
             local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
             local.tm_hour, local.tm_min, local.tm_sec);
    if (strcmp(next, g.clock) == 0) return false;
    memcpy(g.clock, next, sizeof(g.clock));
    return true;
}

static void load_wallpaper(void)
{
    free(g_wall);
    g_wall = NULL;
    uint32_t iw = 0u, ih = 0u;
    uint32_t *img = wm_assets_load_png(WALLPAPER_PATH, &iw, &ih);
    if (!img) return;
    g_wall = malloc((size_t)g_w * g_h * 4u);
    if (g_wall) {
        wm_canvas_t c;
        wm_canvas_init(&c, g_wall, g_w, g_h, g_w);
        uint32_t dw, dh;
        if ((uint64_t)g_w * ih >= (uint64_t)g_h * iw) {
            dw = g_w;
            dh = (uint32_t)(((uint64_t)ih * g_w + iw - 1u) / iw);
        } else {
            dh = g_h;
            dw = (uint32_t)(((uint64_t)iw * g_h + ih - 1u) / ih);
        }
        wm_canvas_fill(&c, (wm_rect_t){ 0, 0, g_w, g_h }, th()->bg);
        wm_canvas_blit_scaled(&c, (wm_rect_t){ ((int32_t)g_w - (int32_t)dw) / 2,
                                               ((int32_t)g_h - (int32_t)dh) / 2, dw, dh },
                              img, iw, ih, 255u, 0u);
    }
    free(img);
}

static bool open_display(void)
{
    display_topology_t topology;
    memset(&topology, 0, sizeof(topology));
    if (display_get_topology(&topology) >= 0) g_display_generation = topology.generation;
    g_fb = (uint32_t *)sys_get_display_framebuffer();
    g_w = get_display_width();
    g_h = get_display_height();
    g_fb_stride = get_display_stride();
    return g_fb && g_w && g_h;
}

static void poll_display(void)
{
    static uint64_t last_ms;
    uint64_t now = get_uptime_ms();
    if (now - last_ms < 250u) return;
    last_ms = now;

    display_topology_t topology;
    memset(&topology, 0, sizeof(topology));
    if (display_get_topology(&topology) < 0 || !topology.width || !topology.height ||
        (topology.generation == g_display_generation &&
         topology.width == g_w && topology.height == g_h))
        return;

    uint32_t old_w = g_w, old_h = g_h;
    layers_close();
    if (!open_display()) {
        g_display_generation = 0u;
        g_w = old_w;
        g_h = old_h;
        return;
    }
    if (g_w != old_w || g_h != old_h) {
        free(g_scene);
        g_scene = NULL;
        load_wallpaper();
        if (g.mx >= (int32_t)g_w) g.mx = (int32_t)g_w - 1;
        if (g.my >= (int32_t)g_h) g.my = (int32_t)g_h - 1;
    }
    g_shown = false;
    (void)layers_open(g_w, g_h);
}

static bool on_power_key(uint16_t code)
{
    switch (code) {
    case KEY_POWER:
        system_shutdown();
        return true;
    case KEY_SLEEP:
    case KEY_LID_CLOSED:
        (void)system_sleep();
        return true;
    case KEY_WAKEUP:
    case KEY_LID_OPENED:
        g_shown = false;
        return true;
    default:
        return false;
    }
}

int _start(void);

int _start(void)
{
    char argument[64] = {0};
    if (process_get_launch_argument(argument, sizeof(argument)) >= 0 &&
        (desks_clean_as(argument) || snapshots_restore_as(argument))) {
        process_exit(0);
    }
    (void)settings_load_machine(&g_machine);
    wm_scale_set(g_machine.scale);
    language_set(g_machine.language);
    wm_theme_set_defaults(&g_wt);
    (void)wm_theme_load(&g_wt, THEME_SHIPPED);
    (void)wm_theme_load(&g_wt, THEME_USER);

    if (!open_display()) {
        for (;;) sleep_ms(1000);
    }

    (void)wm_font_init(&g_font);
    load_wallpaper();
    g_logo = wm_assets_load_png(LOGO_PATH, &g_logo_w, &g_logo_h);

    memset(&g, 0, sizeof(g));
    g.mx = (int32_t)g_w / 2;
    g.my = (int32_t)g_h / 2;
    (void)update_clock();

    accounts_protect_files();
    (void)firewall_apply_saved();
    remote_login_keep();
    file_share_keep();
    g_count = accounts_load(g_accounts, ACCOUNTS_MAX);
    g.sel = 0;
    try_autologin();

    if (!desks_any_shown()) {
        g.sel = g_count ? 0 : -1;
        if (g_count) show_signin();
        else show_create();
        (void)layers_open(g_w, g_h);
    }

    for (;;) {
        if (follow_desks()) continue;
        poll_display();
        int32_t old_x = g.mx, old_y = g.my;

        input_keyboard_event_t ev;
        while (input_read_keyboard(&ev) > 0) {
            keymap_apply(g_machine.keyboard, &ev);
            if (!ev.pressed) {
                (void)key_edge(ev.keycode, false);
                continue;
            }
            if (!key_edge(ev.keycode, true)) continue;
            if (!on_power_key(ev.keycode)) on_key(&ev);
        }
        (void)poll_mouse();
        (void)update_clock();
        (void)list_scroll_step(get_uptime_ms());
        refresh(old_x, old_y);
        sleep_ms(16);
    }
}
