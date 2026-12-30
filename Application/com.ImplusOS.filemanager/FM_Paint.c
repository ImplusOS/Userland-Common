#include "Language.h"
#include "FM.h"

#include <stdio.h>
#include <string.h>

#include "Process.h"
#include "Window.h"

const theme_t *fm_theme(void) { return &g.app->theme; }
#define TH fm_theme()

static void hot_add(int32_t x, int32_t y, int32_t w, int32_t h, fm_hot_kind_t kind,
                    int32_t a, int32_t b)
{
    if (g.hot_count >= FM_MAX_HOT || w <= 0 || h <= 0) return;
    fm_hot_t *t = &g.hot[g.hot_count++];
    t->x = x; t->y = y; t->w = w; t->h = h; t->kind = kind; t->a = a; t->b = b;
}

const fm_hot_t *fm_hot_at(int32_t x, int32_t y)
{
    for (uint32_t i = g.hot_count; i-- > 0u;) {
        const fm_hot_t *t = &g.hot[i];
        if (x >= t->x && y >= t->y && x < t->x + t->w && y < t->y + t->h) return t;
    }
    return NULL;
}

static bool modal(void) { return g.menu_open || g.dlg.kind != DLG_NONE; }

static bool hovered(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!g.pin || modal()) return false;
    return g.px >= x && g.py >= y && g.px < x + w && g.py < y + h;
}

static void text_mid(ui_canvas_t *c, int32_t x, int32_t y, int32_t h, const char *s,
                     float px, uint32_t col, int32_t clip)
{
    ui_draw_label(c, x, y, h, s, px, col, clip, TEXT_WEIGHT_REGULAR);
}

static void text_right(ui_canvas_t *c, int32_t right, int32_t y, int32_t h,
                       const char *s, float px, uint32_t col)
{
    text_mid(c, right - ui_text_width(s, px), y, h, s, px, col, 0);
}

static int32_t prefix_width(const char *s, uint32_t n, float px)
{
    char tmp[FM_EDIT_MAX];
    if (n >= sizeof(tmp)) n = sizeof(tmp) - 1u;
    memcpy(tmp, s, n);
    tmp[n] = '\0';
    return ui_text_width(tmp, px);
}

static void text_fit(ui_canvas_t *c, int32_t x, int32_t y, int32_t h, const char *s,
                     float px, uint32_t col, int32_t width)
{
    if (width <= 0) return;
    if (ui_text_width(s, px) <= width) { text_mid(c, x, y, h, s, px, col, 0); return; }
    char buf[FM_NAME_MAX + 8];
    size_t n = strlen(s);
    if (n >= FM_NAME_MAX) n = FM_NAME_MAX - 1;
    int32_t ell = ui_text_width("…", px);
    while (n > 0) {
        --n;
        while (n > 0 && ((unsigned char)s[n] & 0xC0u) == 0x80u) --n;
        memcpy(buf, s, n);
        buf[n] = '\0';
        if (ui_text_width(buf, px) + ell <= width) break;
    }
    snprintf(buf + n, sizeof(buf) - n, "…");
    text_mid(c, x, y, h, buf, px, col, 0);
}

static void icon_button(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h,
                        ui_icon_t icon, bool enabled, fm_hot_kind_t kind, int32_t a,
                        const char *tip, const char **tip_out)
{
    uint32_t fg = enabled ? TH->text : color_alpha(TH->text, THEME_DISABLED_PCT);
    if (enabled && hovered(x, y, w, h)) {
        ui_draw_round(c, x, y, w, h, THEME_RADIUS, color_alpha(TH->text, THEME_HOVER_PCT));
        if (tip && tip_out) *tip_out = tip;
    }
    ui_draw_icon(c, x + (w - 20) / 2, y + (h - 20) / 2, 20, icon, fg);
    if (enabled) hot_add(x, y, w, h, kind, a, 0);
}

static int32_t label_button(ui_canvas_t *c, int32_t x, int32_t y, int32_t h, const char *label,
                            ui_icon_t icon, uint32_t icon_col, bool drop, bool enabled,
                            fm_cmd_t cmd)
{
    float px = THEME_FONT_BODY;
    int32_t w = ui_text_width(label, px) + (icon ? 40 : 16) + (drop ? 22 : 0);
    uint32_t fg = enabled ? TH->text : color_alpha(TH->text, THEME_DISABLED_PCT);
    if (enabled && hovered(x, y, w, h))
        ui_draw_round(c, x, y, w, h, THEME_RADIUS, color_alpha(TH->text, THEME_HOVER_PCT));
    int32_t tx = x + 8;
    if (icon) {
        ui_draw_icon(c, x + 8, y + (h - 20) / 2, 20, icon, enabled ? icon_col : fg);
        tx = x + 34;
    }
    text_mid(c, tx, y, h, label, px, fg, 0);
    if (drop) ui_draw_icon(c, x + w - 22, y + (h - 16) / 2, 16, UI_ICON_CHEVRON_DOWN, fg);
    if (enabled) hot_add(x, y, w, h, HOT_CMD, (int32_t)cmd, 0);
    return w;
}

static void vrule(ui_canvas_t *c, int32_t x, int32_t y, int32_t h)
{
    ui_draw_fill(c, x, y, 1, h, TH->border);
}

static void report_text_cursor(int32_t x, int32_t y, int32_t h)
{
    static int32_t last_x = -1, last_y = -1;
    if (x == last_x && y == last_y) return;
    last_x = x;
    last_y = y;
    ui_set_text_cursor(x, y, h);
}

static void paint_edit_text(ui_canvas_t *c, const fm_edit_t *e, int32_t x, int32_t y,
                            int32_t w, int32_t h, float px, bool focused)
{
    int32_t full = ui_text_width(e->buf, px);
    int32_t caret_x = prefix_width(e->buf, e->caret, px);

    int32_t shift = 0;
    if (caret_x > w - 4) shift = caret_x - (w - 4);
    if (full - shift < w - 4 && full > w - 4) shift = full - (w - 4);
    if (shift < 0) shift = 0;
    uint32_t s0 = e->anchor < e->caret ? e->anchor : e->caret;
    uint32_t s1 = e->anchor < e->caret ? e->caret : e->anchor;
    if (focused && s1 > s0) {
        int32_t a = prefix_width(e->buf, s0, px) - shift, b = prefix_width(e->buf, s1, px) - shift;
        if (a < 0) a = 0;
        if (b > w) b = w;
        if (b > a) ui_draw_fill(c, x + a, y + 5, b - a, h - 10, color_alpha(TH->accent, 30u));
    }

    if (shift == 0) text_mid(c, x, y, h, e->buf, px, TH->text, w);
    else {

        uint32_t i = 0;
        while (i < e->len && prefix_width(e->buf, i, px) < shift) {
            ++i;
            while (i < e->len && ((unsigned char)e->buf[i] & 0xC0u) == 0x80u) ++i;
        }
        int32_t off = prefix_width(e->buf, i, px) - shift;
        text_mid(c, x + off, y, h, e->buf + i, px, TH->text, w - off);
    }
    if (focused) report_text_cursor(x + caret_x - shift, y, h);
    if (focused && (get_uptime_ms() / 530u) % 2u == 0u)
        ui_draw_fill(c, x + caret_x - shift, y + 7, 2, h - 14, TH->text);
}

static void paint_breadcrumbs(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    float px = THEME_FONT_BODY;

    const char *seg[64];
    uint32_t seglen[64], segend[64], n = 0;
    seg[n] = "PC"; seglen[n] = 2; segend[n] = 1; ++n;
    const char *p = g.cwd;
    while (*p && n < 64) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char *s = p;
        while (*p && *p != '/') ++p;
        seg[n] = s;
        seglen[n] = (uint32_t)(p - s);
        segend[n] = (uint32_t)(p - g.cwd);
        ++n;
    }

    int32_t widths[64], total = 24;
    for (uint32_t i = 0; i < n; ++i) {
        char tmp[FM_NAME_MAX];
        uint32_t l = seglen[i] < sizeof(tmp) - 1 ? seglen[i] : (uint32_t)sizeof(tmp) - 1;
        memcpy(tmp, seg[i], l);
        tmp[l] = '\0';
        widths[i] = ui_text_width(tmp, px) + 16 + 20;
        total += widths[i];
    }
    uint32_t first = 0;
    while (first + 1 < n && total > w - 40) { total -= widths[first]; ++first; }

    int32_t cx = x + 6;
    ui_draw_icon(c, cx, y + (h - 18) / 2, 18, first == 0 ? UI_ICON_COMPUTER : UI_ICON_MORE,
                 TH->text_dim);
    cx += 24;
    for (uint32_t i = first; i < n; ++i) {
        if (i != first || first != 0) {
            ui_draw_icon(c, cx, y + (h - 14) / 2, 14, UI_ICON_CHEVRON_RIGHT, TH->text_dim);
            cx += 18;
        }
        char tmp[FM_NAME_MAX];
        uint32_t l = seglen[i] < sizeof(tmp) - 1 ? seglen[i] : (uint32_t)sizeof(tmp) - 1;
        memcpy(tmp, seg[i], l);
        tmp[l] = '\0';
        int32_t tw = ui_text_width(tmp, px) + 12;
        if (cx + tw > x + w - 4) tw = x + w - 4 - cx;
        if (tw <= 8) break;
        if (hovered(cx, y + 4, tw, h - 8))
            ui_draw_round(c, cx, y + 4, tw, h - 8, THEME_RADIUS_SMALL, color_alpha(TH->text, THEME_HOVER_PCT));
        text_mid(c, cx + 6, y, h, tmp, px, i + 1 == n ? TH->text : TH->text_dim, tw - 8);
        hot_add(cx, y + 4, tw, h - 8, HOT_CRUMB, (int32_t)segend[i], 0);
        cx += tw + 2;
    }
}

static void paint_top(ui_canvas_t *c, int32_t w, const char **tip)
{
    int32_t y = 8, bh = 36;
    icon_button(c, 8, y, 36, bh, UI_ICON_BACK, g.hist_i > 0, HOT_BACK, 0, TR("戻る (Alt+←)"), tip);
    icon_button(c, 46, y, 36, bh, UI_ICON_FORWARD, g.hist_i + 1 < g.hist_n, HOT_FORWARD, 0,
                TR("進む (Alt+→)"), tip);
    icon_button(c, 84, y, 36, bh, UI_ICON_UP, strcmp(g.cwd, "/") != 0, HOT_UP, 0,
                TR("上へ (Alt+↑)"), tip);
    icon_button(c, 122, y, 36, bh, UI_ICON_REFRESH, true, HOT_REFRESH, 0, TR("最新の情報に更新 (F5)"),
                tip);

    int32_t sw = w < 900 ? 200 : 280;
    int32_t ax = 168, aw = w - ax - sw - 20, ah = 34, ay = (FM_TOP_H - ah) / 2;
    bool aedit = g.focus == FOCUS_ADDRESS;
    ui_draw_field(c, ax, ay, aw, ah, THEME_RADIUS, aedit);
    hot_add(ax, ay, aw, ah, HOT_ADDRESS, 0, 0);
    if (aedit) paint_edit_text(c, &g.address, ax + 12, ay, aw - 24, ah, THEME_FONT_BODY, true);
    else paint_breadcrumbs(c, ax + 2, ay, aw - 4, ah);

    int32_t sx = w - sw - 12;
    bool sfocus = g.focus == FOCUS_SEARCH;
    ui_draw_field(c, sx, ay, sw, ah, THEME_RADIUS, sfocus);
    hot_add(sx, ay, sw, ah, HOT_SEARCH, 0, 0);
    if (g.search.len || sfocus) {
        paint_edit_text(c, &g.search, sx + 12, ay, sw - 48, ah, THEME_FONT_BODY, sfocus);
    } else {
        char hint[160];
        snprintf(hint, sizeof(hint), TR("%s の検索"), fm_folder_display_name(g.cwd));
        text_fit(c, sx + 12, ay, ah, hint, THEME_FONT_BODY, TH->text_dim, sw - 48);
    }
    if (g.search.len) {
        icon_button(c, sx + sw - 34, ay + 3, 28, ah - 6, UI_ICON_CLOSE, true, HOT_SEARCH_CLEAR, 0,
                    TR("検索をクリア"), tip);
    } else {
        ui_draw_icon(c, sx + sw - 30, ay + (ah - 18) / 2, 18, UI_ICON_SEARCH, TH->text_dim);
    }
}

static void paint_commands(ui_canvas_t *c, int32_t w, const char **tip)
{
    int32_t y = FM_TOP_H + 6, h = FM_CMD_H - 12;
    int32_t x = 12;
    if (fm_in_trash()) {
        x += label_button(c, x, y, h, TR("元の場所に戻す"), UI_ICON_RESTART, TH->accent, false,
                          fm_command_enabled(CMD_RESTORE), CMD_RESTORE) + 4;
        x += label_button(c, x, y, h, TR("ごみ箱を空にする"), UI_ICON_TRASH, TH->danger, false,
                          fm_command_enabled(CMD_EMPTY_TRASH), CMD_EMPTY_TRASH) + 8;
    } else {
        x += label_button(c, x, y, h, TR("新規作成"), UI_ICON_NEW_FOLDER, TH->accent, true,
                          fm_command_enabled(CMD_NEW_MENU), CMD_NEW_MENU) + 8;
    }
    vrule(c, x, y + 6, h - 12);
    x += 9;
    static const struct { ui_icon_t icon; fm_cmd_t cmd; const char *tip; } k[] = {
        { UI_ICON_CUT,    CMD_CUT,    "切り取り (Ctrl+X)" },
        { UI_ICON_COPY,   CMD_COPY,   "コピー (Ctrl+C)" },
        { UI_ICON_PASTE,  CMD_PASTE,  "貼り付け (Ctrl+V)" },
        { UI_ICON_RENAME, CMD_RENAME, "名前の変更 (F2)" },
        { UI_ICON_TRASH,  CMD_DELETE, "削除 (Delete)" },
    };
    for (size_t i = 0; i < sizeof(k) / sizeof(k[0]); ++i) {
        icon_button(c, x, y, 40, h, k[i].icon, fm_command_enabled(k[i].cmd), HOT_CMD,
                    (int32_t)k[i].cmd, TR(k[i].tip), tip);
        x += 42;
    }
    x += 6;
    vrule(c, x, y + 6, h - 12);
    x += 9;
    x += label_button(c, x, y, h, TR("並べ替え"), UI_ICON_SORT, TH->text, true, true, CMD_SORT_MENU) + 4;
    x += label_button(c, x, y, h, TR("表示"), g.view_mode == VIEW_ICONS ? UI_ICON_APPS : UI_ICON_MENU,
                      TH->text, true, true, CMD_VIEW_MENU) + 4;
    icon_button(c, x, y, 40, h, UI_ICON_MORE, true, HOT_CMD, CMD_MORE_MENU, TR("もっと見る"), tip);

    const char *pl = TR("プレビュー");
    int32_t pw = ui_text_width(pl, THEME_FONT_BODY) + 44;
    int32_t pxx = w - pw - 12;
    if (pxx > x + 48) {
        if (g.show_preview) ui_draw_round(c, pxx, y, pw, h, THEME_RADIUS, TH->accent_soft);
        label_button(c, pxx, y, h, pl, UI_ICON_INFO, TH->text, false, true, CMD_TOGGLE_PREVIEW);
    }
}

static void draw_eject(ui_canvas_t *c, int32_t x, int32_t y, uint32_t color)
{
    for (int32_t i = 0; i < 7; ++i) ui_draw_fill(c, x + 6 - i, y + i, 2 * i + 2, 1, color);
    ui_draw_fill(c, x, y + 10, 14, 2, color);
}

static void paint_nav(ui_canvas_t *c, int32_t y0, int32_t h)
{
    int32_t y = y0 + 8;
    for (uint32_t i = 0; i < fm_place_count(); ++i) {
        const fm_place_t *pl = fm_place(i);
        if (pl->rule) {
            ui_draw_fill(c, 16, y + 4, FM_NAV_W - 32, 1, TH->border);
            y += 9;
        }
        int32_t ix = 8, iw = FM_NAV_W - 16, ih = 34;
        if (y + ih > y0 + h) break;
        bool sel = strcmp(g.cwd, pl->path) == 0;
        if (sel) ui_draw_round(c, ix, y, iw, ih, THEME_RADIUS, TH->accent_soft);
        else if (hovered(ix, y, iw, ih))
            ui_draw_round(c, ix, y, iw, ih, THEME_RADIUS, color_alpha(TH->text, THEME_HOVER_PCT));
        if (sel) ui_draw_round(c, ix, y + 9, 3, ih - 18, 2, TH->accent);
        ui_draw_icon(c, ix + 14, y + 7, 20, pl->icon, pl->color);
        text_fit(c, ix + 44, y, ih, pl->label, THEME_FONT_BODY,
                 pl->removable && !pl->connected ? TH->text_dim : TH->text,
                 iw - (pl->removable ? 80 : 50));
        hot_add(ix, y, iw, ih, HOT_NAV, (int32_t)i, 0);
        if (pl->removable && pl->connected) {
            const int32_t ex = ix + iw - 32;
            if (hovered(ex, y + 3, 28, 28)) {
                ui_draw_round(c, ex, y + 3, 28, 28, THEME_RADIUS, color_alpha(TH->text, THEME_HOVER_PCT));
            }
            draw_eject(c, ex + 7, y + 10, TH->text_dim);
            hot_add(ex, y + 3, 28, 28, HOT_EJECT, (int32_t)i, 0);
        }
        y += ih + 2;
    }
}

typedef struct { int32_t x, w; } col_t;

static void columns(int32_t w, col_t out[4])
{
    int32_t date_w = 150, type_w = 190, size_w = 96;
    if (w < 640) type_w = 130;
    if (w < 520) { date_w = 0; }
    int32_t name_w = w - date_w - type_w - size_w - 16;
    if (name_w < 160) { type_w = 0; name_w = w - date_w - size_w - 16; }
    out[0].x = 8;               out[0].w = name_w;
    out[1].x = 8 + name_w;      out[1].w = date_w;
    out[2].x = out[1].x + date_w; out[2].w = type_w;
    out[3].x = out[2].x + type_w; out[3].w = size_w;
}

static bool preview_fits(void)
{
    return g.show_preview && g.app->root->w >= FM_NAV_W + FM_LIST_MIN_W + FM_PREVIEW_W;
}

void fm_list_area(int32_t *x, int32_t *y, int32_t *w, int32_t *h)
{
    int32_t cw = g.app->root->w, ch = g.app->root->h;
    int32_t lx = FM_NAV_W, ly = FM_TOP_H + FM_CMD_H;
    int32_t lw = cw - FM_NAV_W - (preview_fits() ? FM_PREVIEW_W : 0);
    int32_t lh = ch - ly - FM_STATUS_H;
    *x = lx; *y = ly; *w = lw; *h = lh;
}

static uint32_t item_icon_color(const fm_entry_t *e, bool cut)
{
    uint32_t col = fm_kind_color((file_kind_t)e->kind);
    if (cut || e->hidden) col = color_alpha(col, 45u);
    return col;
}

static void paint_rename_box(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    ui_draw_round(c, x, y, w, h, THEME_RADIUS_SMALL, TH->accent);
    ui_draw_round(c, x + 1, y + 1, w - 2, h - 2, 3, TH->surface);
    paint_edit_text(c, &g.rename, x + 6, y, w - 12, h, THEME_FONT_BODY, true);
    hot_add(x, y, w, h, HOT_RENAME_BOX, 0, 0);
}

static bool entry_is_cut(const fm_entry_t *e)
{
    if (!g.clip_cut || g.clip_count == 0) return false;
    char full[FM_PATH_MAX];
    fm_join(g.cwd, e->name, full, sizeof(full));
    return fm_clipboard_has_cut(full);
}

static void paint_scrollbar(ui_canvas_t *c, int32_t x, int32_t y, int32_t h, int32_t rows,
                            int32_t vis)
{
    g.scroll_geo.max_scroll = 0;
    if (rows <= vis || h < 40) return;
    const int32_t max = (rows - vis) * fm_scroll_pitch();
    int32_t thumb = h * vis / rows;
    if (thumb < 32) thumb = 32;
    int32_t ty = y;
    if (max > 0) {
        float frac = g.scroll.pos / (float)max;
        if (frac > 1.0f) frac = 1.0f;
        if (frac < 0.0f) frac = 0.0f;
        ty = y + (int32_t)((float)(h - thumb) * frac + 0.5f);
    }
    g.scroll_geo.track_y = y;
    g.scroll_geo.track_h = h;
    g.scroll_geo.thumb_h = thumb;
    g.scroll_geo.max_scroll = max;
    bool over = hovered(x - 4, y, FM_SCROLLBAR_W + 8, h) || g.dragging_thumb;
    if (ty > y) hot_add(x - 2, y, FM_SCROLLBAR_W + 4, ty - y, HOT_TRACK, 0, -1);
    if (ty + thumb < y + h) hot_add(x - 2, ty + thumb, FM_SCROLLBAR_W + 4, y + h - ty - thumb,
                                    HOT_TRACK, 0, 1);
    int32_t bw = over ? 8 : 4;
    ui_draw_round(c, x + (FM_SCROLLBAR_W - bw) / 2, ty, bw, thumb, bw / 2,
                  color_alpha(TH->text, over ? 45u : 28u));
    hot_add(x - 2, ty, FM_SCROLLBAR_W + 4, thumb, HOT_THUMB, 0, 0);
}

static void paint_empty_note(ui_canvas_t *c, int32_t x, int32_t y, int32_t w)
{
    const char *note = !g.cwd_ok ? TR("このフォルダーを開けません。") :
                       g.search.len && fm_search_active() ? TR("検索しています…") :
                       g.search.len ? TR("検索条件に一致する項目はありません。") :
                       fm_in_trash() ? TR("ごみ箱は空です。") : TR("このフォルダーは空です。");
    int32_t tw = ui_text_width(note, THEME_FONT_BODY);
    ui_draw_text(c, x + (w - tw) / 2, y + 28, note, THEME_FONT_BODY, TH->text_dim, 0);
}

static void paint_details(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    col_t col[4];
    columns(w - FM_SCROLLBAR_W - 8, col);
    static const char *const head[4] = { "名前", "更新日時", "種類", "サイズ" };
    static const fm_sort_t key[4] = { SORT_NAME, SORT_MTIME, SORT_KIND, SORT_SIZE };
    float px = THEME_FONT_BODY;

    for (int i = 0; i < 4; ++i) {
        if (col[i].w <= 0) continue;
        int32_t hx = x + col[i].x, hw = col[i].w;
        if (hovered(hx, y, hw, FM_HEAD_H))
            ui_draw_fill(c, hx, y + 4, hw, FM_HEAD_H - 8, color_alpha(TH->text, THEME_HOVER_PCT));
        if (i > 0) vrule(c, hx, y + 8, FM_HEAD_H - 16);
        if (i == 3) text_right(c, hx + hw - 14, y, FM_HEAD_H, TR(head[i]), px, TH->text_dim);
        else text_mid(c, hx + 10, y, FM_HEAD_H, TR(head[i]), px, TH->text_dim, hw - 30);
        if (g.sort == key[i]) {

            int32_t cx = hx + hw / 2, cy = y + 6;
            int32_t tip = g.sort_desc ? cy + 2 : cy - 1, base = g.sort_desc ? cy - 1 : cy + 2;
            ui_draw_line(c, cx - 4, base, cx, tip, 1, TH->text_dim);
            ui_draw_line(c, cx + 4, base, cx, tip, 1, TH->text_dim);
        }
        hot_add(hx, y, hw, FM_HEAD_H, HOT_HEADER, (int32_t)key[i], 0);
    }
    ui_draw_fill(c, x + 8, y + FM_HEAD_H - 1, w - 16, 1, TH->border);

    int32_t ly = y + FM_HEAD_H, lh = h - FM_HEAD_H;
    g.visible_rows = lh / FM_ROW_H;
    if (g.visible_rows < 1) g.visible_rows = 1;
    if (g.ensure_visible && g.focus_index >= 0) {
        const float top = (float)g.focus_index * (float)FM_ROW_H;
        const float bottom = top + (float)FM_ROW_H;
        const float view_px = (float)g.visible_rows * (float)FM_ROW_H;
        if (top < g.scroll.target) g.scroll.target = top;
        else if (bottom > g.scroll.target + view_px) g.scroll.target = bottom - view_px;
        g.ensure_visible = false;
    }
    fm_clamp_scroll();
    hot_add(x, ly, w - FM_SCROLLBAR_W, lh, HOT_LIST_BG, 0, 0);
    if (g.view_count == 0) paint_empty_note(c, x, ly, w);

    const int32_t first = g.scroll.pos > 0.0f ? (int32_t)(g.scroll.pos / (float)FM_ROW_H) : 0;
    const int32_t frac_px = (int32_t)(g.scroll.pos - (float)first * (float)FM_ROW_H + 0.5f);
    const int32_t view_dy = (int32_t)((1.0f - ui_ease_out_cubic(
        ui_anim_progress(g.view_changed_ms, 200u))) * 12.0f + 0.5f);
    const int32_t clip_y0 = c->cy0, clip_y1 = c->cy1;
    c->cy0 = ly;
    c->cy1 = ly + lh;
    for (int32_t r = 0; r <= g.visible_rows; ++r) {
        int32_t v = first + r;
        fm_entry_t *e = fm_view_entry(v);
        if (!e) break;
        int32_t ry = ly - frac_px + view_dy + r * FM_ROW_H;
        if (ry >= ly + lh + view_dy) break;
        int32_t rx = x + 4, rw = w - FM_SCROLLBAR_W - 10;
        bool renaming = g.focus == FOCUS_RENAME && strcmp(e->name, g.rename_from) == 0;
        if (e->selected) ui_draw_round(c, rx, ry + 1, rw, FM_ROW_H - 2, THEME_RADIUS_SMALL, TH->accent_soft);
        else if (hovered(rx, ry, rw, FM_ROW_H))
            ui_draw_round(c, rx, ry + 1, rw, FM_ROW_H - 2, THEME_RADIUS_SMALL, color_alpha(TH->text, THEME_HOVER_PCT));
        if (v == g.focus_index && g.focus == FOCUS_LIST)
            ui_draw_stroke(c, rx, ry + 1, rw, FM_ROW_H - 2, THEME_RADIUS_SMALL, 1, color_alpha(TH->text, 35u));

        hot_add(rx, ry, rw, FM_ROW_H, HOT_ITEM, v, 0);
        bool cut = entry_is_cut(e);
        ui_draw_icon(c, x + col[0].x + 8, ry + (FM_ROW_H - 20) / 2, 20,
                     fm_kind_icon((file_kind_t)e->kind), item_icon_color(e, cut));
        if (e->is_link)
            ui_draw_icon(c, x + col[0].x + 18, ry + FM_ROW_H - 14, 12, UI_ICON_LINK, TH->text);
        uint32_t fg = (cut || e->hidden) ? TH->text_dim : TH->text;
        if (renaming) {
            paint_rename_box(c, x + col[0].x + 34, ry + 2, col[0].w - 40, FM_ROW_H - 4);
        } else {
            text_fit(c, x + col[0].x + 38, ry, FM_ROW_H, e->name, px, fg, col[0].w - 44);
        }
        char buf[96];
        if (col[1].w > 0) {
            fm_format_time(e->mtime, buf, sizeof(buf));
            text_fit(c, x + col[1].x + 10, ry, FM_ROW_H, buf, px, TH->text_dim, col[1].w - 14);
        }
        if (col[2].w > 0) {
            char kb[96];
            text_fit(c, x + col[2].x + 10, ry, FM_ROW_H, fm_kind_label(e, kb, sizeof(kb)), px,
                     TH->text_dim, col[2].w - 14);
        }
        if (!e->is_dir && col[3].w > 0) {
            fm_format_size(e->size, buf, sizeof(buf));
            text_right(c, x + col[3].x + col[3].w - 14, ry, FM_ROW_H, buf, px, TH->text_dim);
        }
    }
    c->cy0 = clip_y0;
    c->cy1 = clip_y1;
    paint_scrollbar(c, x + w - FM_SCROLLBAR_W - 4, ly + 2, lh - 4, fm_rows_total(), g.visible_rows);
}

static void tile_label(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, const char *s,
                       uint32_t col)
{
    float px = THEME_FONT_SMALL + 1.0f;
    size_t n = strlen(s);
    if (ui_text_width(s, px) <= w) {
        int32_t tw = ui_text_width(s, px);
        ui_draw_text(c, x + (w - tw) / 2, y, s, px, col, 0);
        return;
    }

    size_t cut = 0;
    char line[FM_NAME_MAX];
    for (size_t i = 1; i <= n; ++i) {
        if (i < n && ((unsigned char)s[i] & 0xC0u) == 0x80u) continue;
        memcpy(line, s, i);
        line[i] = '\0';
        if (ui_text_width(line, px) > w) break;
        cut = i;
    }
    if (cut == 0) cut = 1;
    memcpy(line, s, cut);
    line[cut] = '\0';
    int32_t tw = ui_text_width(line, px);
    ui_draw_text(c, x + (w - tw) / 2, y, line, px, col, 0);
    const char *rest = s + cut;
    tw = ui_text_width(rest, px);
    if (tw <= w) ui_draw_text(c, x + (w - tw) / 2, y + 16, rest, px, col, 0);
    else text_fit(c, x + 2, y + 15, 18, rest, px, col, w - 4);
}

static void paint_icons(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    int32_t pad = 12;
    int32_t avail = w - FM_SCROLLBAR_W - pad * 2;
    g.tiles_per_row = avail / FM_TILE_W;
    if (g.tiles_per_row < 1) g.tiles_per_row = 1;
    int32_t gap = (avail - g.tiles_per_row * FM_TILE_W) / (g.tiles_per_row > 1 ? g.tiles_per_row : 1);
    if (gap > 16) gap = 16;
    int32_t ly = y + 8, lh = h - 8;
    g.visible_rows = lh / FM_TILE_H;
    if (g.visible_rows < 1) g.visible_rows = 1;
    if (g.ensure_visible && g.focus_index >= 0) {
        const int32_t row = g.focus_index / g.tiles_per_row;
        const float top = (float)row * (float)FM_TILE_H;
        const float bottom = top + (float)FM_TILE_H;
        const float view_px = (float)g.visible_rows * (float)FM_TILE_H;
        if (top < g.scroll.target) g.scroll.target = top;
        else if (bottom > g.scroll.target + view_px) g.scroll.target = bottom - view_px;
        g.ensure_visible = false;
    }
    fm_clamp_scroll();
    hot_add(x, ly, w - FM_SCROLLBAR_W, lh, HOT_LIST_BG, 0, 0);
    if (g.view_count == 0) paint_empty_note(c, x, ly, w);

    const int32_t first = g.scroll.pos > 0.0f ? (int32_t)(g.scroll.pos / (float)FM_TILE_H) : 0;
    const int32_t frac_px = (int32_t)(g.scroll.pos - (float)first * (float)FM_TILE_H + 0.5f);
    const int32_t view_dy = (int32_t)((1.0f - ui_ease_out_cubic(
        ui_anim_progress(g.view_changed_ms, 200u))) * 12.0f + 0.5f);
    const int32_t clip_y0 = c->cy0, clip_y1 = c->cy1;
    c->cy0 = ly;
    c->cy1 = ly + lh;
    for (int32_t r = 0; r <= g.visible_rows; ++r) {
        for (int32_t k = 0; k < g.tiles_per_row; ++k) {
            int32_t v = (first + r) * g.tiles_per_row + k;
            fm_entry_t *e = fm_view_entry(v);
            if (!e) break;
            int32_t tx = x + pad + k * (FM_TILE_W + gap),
                    ty = ly - frac_px + view_dy + r * FM_TILE_H;
            if (ty >= ly + lh + view_dy) break;
            bool renaming = g.focus == FOCUS_RENAME && strcmp(e->name, g.rename_from) == 0;
            if (e->selected) ui_draw_round(c, tx, ty, FM_TILE_W, FM_TILE_H - 6, THEME_RADIUS, TH->accent_soft);
            else if (hovered(tx, ty, FM_TILE_W, FM_TILE_H - 6))
                ui_draw_round(c, tx, ty, FM_TILE_W, FM_TILE_H - 6, 6,
                              color_alpha(TH->text, THEME_HOVER_PCT));
            if (v == g.focus_index && g.focus == FOCUS_LIST)
                ui_draw_stroke(c, tx, ty, FM_TILE_W, FM_TILE_H - 6, THEME_RADIUS, 1, color_alpha(TH->text, 35u));
            hot_add(tx, ty, FM_TILE_W, FM_TILE_H - 6, HOT_ITEM, v, 0);
            bool cut = entry_is_cut(e);
            ui_draw_icon(c, tx + (FM_TILE_W - 52) / 2, ty + 8, 52, fm_kind_icon((file_kind_t)e->kind),
                         item_icon_color(e, cut));
            if (e->is_link)
                ui_draw_icon(c, tx + (FM_TILE_W - 52) / 2 + 2, ty + 44, 16, UI_ICON_LINK, TH->text);
            if (renaming) paint_rename_box(c, tx - 4, ty + 64, FM_TILE_W + 8, 28);
            else tile_label(c, tx + 4, ty + 66, FM_TILE_W - 8, e->name,
                            (cut || e->hidden) ? TH->text_dim : TH->text);
        }
    }
    c->cy0 = clip_y0;
    c->cy1 = clip_y1;
    paint_scrollbar(c, x + w - FM_SCROLLBAR_W - 4, ly + 2, lh - 4, fm_rows_total(), g.visible_rows);
}

static void kv(ui_canvas_t *c, int32_t x, int32_t *y, int32_t w, const char *k, const char *v)
{
    ui_draw_text(c, x, *y, k, THEME_FONT_SMALL, TH->text_dim, w);
    ui_draw_text(c, x, *y + 17, v, THEME_FONT_BODY, TH->text, w);
    *y += 44;
}

static void paint_preview(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h)
{
    vrule(c, x, y + 8, h - 16);
    int32_t ix = x + 20, iw = w - 40, cy = y + 20;
    const fm_preview_t *pv = &g.preview;
    char buf[160];
    if (pv->kind == PV_NONE) {
        const char *t = TR("プレビューするファイルを選択します。");
        ui_draw_icon(c, x + (w - 48) / 2, y + h / 2 - 60, 48, UI_ICON_INFO, TH->text_dim);
        int32_t tw = ui_text_width(t, THEME_FONT_BODY);
        ui_draw_text(c, x + (w - tw) / 2, y + h / 2, t, THEME_FONT_BODY, TH->text_dim, iw);
        return;
    }
    if (pv->kind == PV_MULTI) {
        ui_draw_icon(c, x + (w - 64) / 2, cy + 20, 64, UI_ICON_COPY, TH->text_dim);
        snprintf(buf, sizeof(buf), TR("%u 個の項目を選択"), pv->multi_count);
        int32_t tw = ui_text_width(buf, THEME_FONT_LARGE);
        ui_draw_text(c, x + (w - tw) / 2, cy + 104, buf, THEME_FONT_LARGE, TH->text, iw);
        char sz[64];
        fm_format_size_exact(pv->multi_bytes, sz, sizeof(sz));
        tw = ui_text_width(sz, THEME_FONT_BODY);
        ui_draw_text(c, x + (w - tw) / 2, cy + 132, sz, THEME_FONT_BODY, TH->text_dim, iw);
        return;
    }
    fm_entry_t *e = fm_single_selection();
    if (!e) return;

    int32_t art_h = 150;
    if (pv->kind == PV_IMAGE && pv->pixels) {
        art_h = pv->ph + 16;
        int32_t ax = x + (w - pv->pw) / 2;
        ui_draw_round(c, ax - 4, cy - 4, pv->pw + 8, pv->ph + 8, THEME_RADIUS, TH->surface_alt);
        ui_draw_image(c, ax, cy, pv->pw, pv->ph, pv->pixels, pv->pw);
    } else if (pv->kind != PV_TEXT) {
        ui_draw_icon(c, x + (w - 96) / 2, cy + 16, 96, fm_kind_icon((file_kind_t)e->kind),
                     fm_kind_color((file_kind_t)e->kind));
    } else {
        art_h = 0;
    }
    cy += art_h;

    ui_draw_text_weight(c, ix, cy, fm_basename(e->name), THEME_FONT_LARGE, TH->text, iw,
                        TEXT_WEIGHT_SEMIBOLD);
    cy += 26;
    char kb[96];
    ui_draw_text(c, ix, cy, fm_kind_label(e, kb, sizeof(kb)), THEME_FONT_SMALL, TH->text_dim, iw);
    cy += 28;

    if (pv->kind == PV_TEXT && pv->text) {

        int32_t sh = y + h - cy - 16;
        ui_draw_round(c, ix - 6, cy, iw + 12, sh, THEME_RADIUS, TH->surface_alt);
        int32_t ty = cy + 8;
        const char *p = pv->text;
        char line[512];
        while (*p && ty + 18 < cy + sh) {
            const char *nl = strchr(p, '\n');
            size_t n = nl ? (size_t)(nl - p) : strlen(p);
            if (n >= sizeof(line)) n = sizeof(line) - 1;
            memcpy(line, p, n);
            line[n] = '\0';
            ui_draw_text(c, ix, ty, line, THEME_FONT_SMALL, TH->text, iw);
            ty += 17;
            if (!nl) break;
            p = nl + 1;
        }
        return;
    }

    if (pv->kind == PV_IMAGE) {
        snprintf(buf, sizeof(buf), "%d × %d", pv->iw, pv->ih);
        kv(c, ix, &cy, iw, TR("大きさ"), buf);
    }
    if (pv->kind == PV_FOLDER) {
        if (pv->error[0]) snprintf(buf, sizeof(buf), "%s", pv->error);
        else snprintf(buf, sizeof(buf), TR("%u%s 個の項目"), pv->folder_items, pv->folder_more ? "+" : "");
        kv(c, ix, &cy, iw, TR("内容"), buf);
    }
    if (pv->kind == PV_PROGRAM) {
        kv(c, ix, &cy, iw, "CPU", fm_pe_machine_label(pv->pe.machine));
        const char *sub = pv->pe.subsystem == 2 ? TR("GUI アプリケーション") :
                          pv->pe.subsystem == 3 ? TR("コンソール アプリケーション") : TR("その他");
        if (pv->pe.installer) {
            snprintf(buf, sizeof(buf), TR("%s インストーラー"), pv->pe.installer_name);
            sub = buf;
        }
        kv(c, ix, &cy, iw, TR("種類"), sub);
        if (pv->pe.machine == 0x014c) {

            int32_t bh = 92;
            ui_draw_round(c, ix - 6, cy, iw + 12, bh, THEME_RADIUS, TH->surface_alt);
            ui_draw_icon(c, ix, cy + 10, 20, UI_ICON_INFO, TH->text);
            ui_draw_text(c, ix + 28, cy + 10, TR("32 ビット プログラム"), THEME_FONT_BODY, TH->text, iw - 28);
            ui_draw_text(c, ix, cy + 36, TR("Wine の WoW64 で実行します。"), THEME_FONT_SMALL,
                         TH->text_dim, iw);
            ui_draw_text(c, ix, cy + 53, TR("遅く、動かないものもあります。"), THEME_FONT_SMALL,
                         TH->text_dim, iw);
            cy += bh + 12;
        }
    }
    if (pv->kind == PV_PLAIN && pv->error[0]) kv(c, ix, &cy, iw, TR("プレビュー"), pv->error);
    if (!e->is_dir) {
        char sz[64];
        fm_format_size_exact(e->size, sz, sizeof(sz));
        kv(c, ix, &cy, iw, TR("サイズ"), sz);
    }
    if (pv->info_ok && (pv->info.flags & FILE_INFO_TIMES_REAL)) {
        fm_format_time(pv->info.mtime_sec, buf, sizeof(buf));
        kv(c, ix, &cy, iw, TR("更新日時"), buf);
        if (pv->info.flags & FILE_INFO_HAS_BTIME) {
            fm_format_time(pv->info.btime_sec, buf, sizeof(buf));
            kv(c, ix, &cy, iw, TR("作成日時"), buf);
        }
    }
    if (pv->info_ok && (pv->info.flags & FILE_INFO_SYMLINK) && cy + 44 < y + h)
        kv(c, ix, &cy, iw, TR("リンク先"), pv->info.link_target);
}

static void paint_status(ui_canvas_t *c, int32_t w, int32_t h)
{
    int32_t y = h - FM_STATUS_H;
    float px = THEME_FONT_SMALL;
    char buf[320];
    int32_t x = 16;
    if (fm_job_active()) {
        const fm_job_status_t *j = fm_job_status();
        char sz[48];
        fm_format_size_exact(j->bytes_done, sz, sizeof(sz));
        if (j->op == JOB_DELETE)
            snprintf(buf, sizeof(buf), TR("%s: %s  (%u 個完了)"), j->verb, j->current, j->items_done);
        else
            snprintf(buf, sizeof(buf), TR("%s: %s  (%u 個完了, %s)"), j->verb, j->current, j->items_done, sz);

        int32_t bw = 140, bx = x, by = y + FM_STATUS_H / 2 - 2;
        ui_draw_round(c, bx, by, bw, 4, 2, color_alpha(TH->text, 15u));
        int32_t seg = 40, pos = (int32_t)((get_uptime_ms() / 8u) % (uint64_t)(bw + seg)) - seg;
        int32_t s0 = pos < 0 ? 0 : pos, s1 = pos + seg > bw ? bw : pos + seg;
        if (s1 > s0) ui_draw_round(c, bx + s0, by, s1 - s0, 4, 2, TH->accent);
        x += bw + 12;
        text_fit(c, x, y, FM_STATUS_H, buf, px, TH->text, w - x - 140);
        int32_t cx = w - 128;
        if (hovered(cx, y + 4, 24, FM_STATUS_H - 8))
            ui_draw_round(c, cx, y + 4, 24, FM_STATUS_H - 8, THEME_RADIUS_SMALL, color_alpha(TH->text, THEME_HOVER_PCT));
        ui_draw_icon(c, cx + 4, y + (FM_STATUS_H - 16) / 2, 16, UI_ICON_CLOSE, TH->text);
        hot_add(cx, y + 4, 24, FM_STATUS_H - 8, HOT_JOB_CANCEL, 0, 0);
    } else if (g.message[0] && get_uptime_ms() - g.message_ms < 8000u) {
        text_fit(c, x, y, FM_STATUS_H, g.message, px, TH->text, w - x - 100);
    } else {
        uint64_t bytes = 0;
        uint32_t n = fm_selected_count(&bytes);
        int o = snprintf(buf, sizeof(buf), TR("%u 個の項目"), g.view_count);
        if (n > 0 && o > 0 && (size_t)o < sizeof(buf)) {
            char sz[48];
            fm_format_size(bytes, sz, sizeof(sz));
            fm_entry_t *one = fm_single_selection();
            if (n == 1 && one && one->is_dir) snprintf(buf + o, sizeof(buf) - (size_t)o, TR("    %u 個の項目を選択"), n);
            else snprintf(buf + o, sizeof(buf) - (size_t)o, TR("    %u 個の項目を選択  %s"), n, sz);
        }
        if (g.search.len && (fm_search_active() || fm_search_limited())) {
            const size_t l = strlen(buf);
            snprintf(buf + l, sizeof(buf) - l, "%s", fm_search_active()
                     ? TR("    サブフォルダーを検索しています…") : TR("    見つかった項目の一部だけを表示しています"));
        }
        if (!g.cwd_writable && g.cwd_ok) {
            size_t l = strlen(buf);
            snprintf(buf + l, sizeof(buf) - l, TR("    読み取り専用"));
        }
        text_fit(c, x, y, FM_STATUS_H, buf, px, TH->text_dim, w - x - 100);
    }

    int32_t bx = w - 76;
    for (int i = 0; i < 2; ++i) {
        int32_t sx = bx + i * 32;
        bool on = (int)g.view_mode == i;
        if (on) ui_draw_round(c, sx, y + 3, 28, FM_STATUS_H - 6, THEME_RADIUS_SMALL, TH->accent_soft);
        else if (hovered(sx, y + 3, 28, FM_STATUS_H - 6))
            ui_draw_round(c, sx, y + 3, 28, FM_STATUS_H - 6, THEME_RADIUS_SMALL, color_alpha(TH->text, THEME_HOVER_PCT));
        ui_draw_icon(c, sx + 6, y + (FM_STATUS_H - 16) / 2, 16, i == 0 ? UI_ICON_MENU : UI_ICON_APPS,
                     TH->text);
        hot_add(sx, y + 3, 28, FM_STATUS_H - 6, HOT_VIEW_TOGGLE, i, 0);
    }
}

static void paint_menu(ui_canvas_t *c, int32_t cw, int32_t ch)
{
    int32_t w = 248, ih = 32, h = 8;
    for (uint32_t i = 0; i < g.menu_count; ++i) h += ih + (g.menu[i].rule ? 9 : 0);
    int32_t x = g.menu_x, y = g.menu_y;
    if (x + w > cw - 4) x = cw - 4 - w;
    if (y + h > ch - 4) y = ch - 4 - h;
    if (x < 4) x = 4;
    if (y < 4) y = 4;
    y -= (int32_t)((1.0f - ui_ease_out_cubic(ui_anim_progress(g.menu_opened_ms, 160u))) * 8.0f + 0.5f);
    if (y < 4) y = 4;
    hot_add(0, 0, cw, ch, HOT_SCRIM, 0, 0);
    ui_draw_popup(c, x, y, w, h);
    int32_t iy = y + 4;
    for (uint32_t i = 0; i < g.menu_count; ++i) {
        const fm_menu_item_t *it = &g.menu[i];
        if (it->rule) { ui_draw_fill(c, x + 10, iy + 4, w - 20, 1, TH->border); iy += 9; }
        bool over = g.pin && g.px >= x && g.px < x + w && g.py >= iy && g.py < iy + ih;
        uint32_t fg = it->enabled ? TH->text : color_alpha(TH->text, THEME_DISABLED_PCT);
        if (over && it->enabled)
            ui_draw_round(c, x + 4, iy, w - 8, ih, THEME_RADIUS_SMALL, TH->accent_soft);
        if (it->check) ui_draw_icon(c, x + 12, iy + 7, 18, UI_ICON_CHECK, TH->text);
        else if (it->icon) ui_draw_icon(c, x + 12, iy + 7, 18, it->icon, fg);
        text_mid(c, x + 42, iy, ih, it->label, THEME_FONT_BODY, fg, w - 50);
        if (it->enabled) hot_add(x + 4, iy, w - 8, ih, HOT_MENU_ITEM, (int32_t)it->cmd, 0);
        iy += ih;
    }
}

static bool dialog_props(void) { return g.dlg.kind == DLG_PROPERTIES; }
static int32_t dialog_line_h(void) { return dialog_props() ? 30 : 22; }

#define DLG_FIELD_H 44

void fm_dialog_size(uint32_t *w, uint32_t *h)
{
    *w = dialog_props() ? 520u : 480u;
    *h = (uint32_t)(24 + 34 + (int32_t)g.dlg.lines * dialog_line_h() +
                    (int32_t)g.dlg.fields * DLG_FIELD_H + 24 + 40 + 24);
}

const fm_hot_t *fm_dialog_hot_at(int32_t x, int32_t y)
{
    for (uint32_t i = 0; i < g.dlg.hot_count; ++i) {
        const fm_hot_t *t = &g.dlg.hot[i];
        if (x >= t->x && y >= t->y && x < t->x + t->w && y < t->y + t->h) return t;
    }
    return NULL;
}

static void dlg_button(ui_canvas_t *c, int32_t x, int32_t y, int32_t w, int32_t h,
                       const char *label, bool primary, bool danger, int32_t id)
{
    fm_dialog_state_t *d = &g.dlg;
    const bool over = d->pin && d->px >= x && d->px < x + w && d->py >= y && d->py < y + h;
    ui_draw_button(c, x, y, w, h, label, UI_ICON_NONE,
                   !primary ? UI_BUTTON_LINED : danger ? UI_BUTTON_DANGER : UI_BUTTON_FILLED,
                   true, over);
    if (d->hot_count < sizeof(d->hot) / sizeof(d->hot[0])) {
        fm_hot_t *t = &d->hot[d->hot_count++];
        t->x = x; t->y = y; t->w = w; t->h = h;
        t->kind = HOT_DLG_BUTTON; t->a = id; t->b = 0;
    }
}

static void dlg_field(ui_canvas_t *c, int32_t y, uint32_t index)
{
    fm_dialog_state_t *d = &g.dlg;
    const int32_t x = 150, w = c->w - x - 24, h = 34;
    const bool focused = d->active == index;
    text_mid(c, 24, y, h, d->field_label[index], THEME_FONT_BODY, TH->text_dim, x - 32);
    ui_draw_field(c, x, y, w, h, THEME_RADIUS, focused);
    if (!d->field_secret[index]) {
        paint_edit_text(c, &d->field[index], x + 10, y, w - 20, h, THEME_FONT_BODY, focused);
    } else {
        fm_edit_t hidden = {.len = d->field[index].len, .caret = d->field[index].caret,
                            .anchor = d->field[index].anchor};
        memset(hidden.buf, '*', hidden.len);
        paint_edit_text(c, &hidden, x + 10, y, w - 20, h, THEME_FONT_BODY, focused);
    }
    if (d->hot_count < sizeof(d->hot) / sizeof(d->hot[0])) {
        d->hot[d->hot_count++] = (fm_hot_t){
            .x = x, .y = y, .w = w, .h = h, .kind = HOT_DLG_BUTTON,
            .a = FM_DLG_FIELD_BASE + (int32_t)index,
        };
    }
}

void fm_paint_dialog(ui_widget_t *widget, ui_canvas_t *c)
{
    (void)widget;
    const fm_dialog_state_t *d = &g.dlg;
    g.dlg.hot_count = 0;
    bool props = dialog_props();
    int32_t w = c->w, h = c->h;
    int32_t line_h = dialog_line_h();
    int32_t x = 0, y = 0;
    ui_draw_fill(c, 0, 0, w, h, TH->surface);
    int32_t tx = x + 24;
    if (d->icon) {
        ui_draw_icon(c, x + 24, y + 26, 28, d->icon, d->icon_color ? d->icon_color : TH->text);
        tx = x + 64;
    }
    ui_draw_label(c, tx, y + 26, 28, d->title, THEME_FONT_LARGE, TH->text, x + w - 24 - tx,
                  TEXT_WEIGHT_SEMIBOLD);
    int32_t ly = y + 24 + 40;
    for (uint32_t i = 0; i < d->lines; ++i) {
        if (props) {
            ui_draw_text(c, x + 24, ly + 6, d->key[i], THEME_FONT_BODY, TH->text_dim, 120);
            ui_draw_text(c, x + 150, ly + 6, d->line[i], THEME_FONT_BODY, TH->text, w - 174);
            if (i + 1 < d->lines) ui_draw_fill(c, x + 24, ly + line_h - 1, w - 48, 1,
                                               color_alpha(TH->border, 60u));
        } else {
            ui_draw_text(c, x + 24, ly, d->line[i], THEME_FONT_BODY,
                         i == 0 ? TH->text : TH->text_dim, w - 48);
        }
        ly += line_h;
    }
    for (uint32_t i = 0; i < d->fields; ++i) {
        dlg_field(c, ly + 6, i);
        ly += DLG_FIELD_H;
    }
    int32_t bh = 36, by = y + h - 24 - bh, bw = 120;
    int32_t bx = x + w - 24 - bw;
    if (d->cancel[0]) {
        dlg_button(c, bx, by, bw, bh, d->cancel, false, false, 1);
        bx -= bw + 8;
    }
    dlg_button(c, bx, by, bw, bh, d->confirm, true, d->danger, 0);
}

static void paint_tooltip(ui_canvas_t *c, const char *tip, int32_t cw)
{
    int32_t tw = ui_text_width(tip, THEME_FONT_SMALL) + 16, th = 24;
    int32_t x = g.px + 12, y = g.py + 22;
    if (x + tw > cw - 4) x = cw - 4 - tw;
    ui_draw_round(c, x, y, tw, th, THEME_RADIUS_SMALL, TH->border);
    ui_draw_round(c, x + 1, y + 1, tw - 2, th - 2, 3, TH->bg);
    text_mid(c, x + 8, y, th, tip, THEME_FONT_SMALL, TH->text, 0);
}

void fm_paint(ui_widget_t *w, ui_canvas_t *c)
{
    (void)w;
    int32_t cw = c->w, ch = c->h;
    g.hot_count = 0;
    const char *tip = NULL;

    ui_draw_fill(c, 0, 0, cw, ch, TH->bg);
    paint_top(c, cw, &tip);
    paint_commands(c, cw, &tip);
    ui_draw_fill(c, 0, FM_TOP_H + FM_CMD_H - 1, cw, 1, TH->border);

    int32_t by = FM_TOP_H + FM_CMD_H, bh = ch - by - FM_STATUS_H;
    paint_nav(c, by, bh);

    int32_t lx, ly, lw, lh;
    fm_list_area(&lx, &ly, &lw, &lh);
    ui_draw_fill(c, lx, ly, cw - lx, lh, TH->surface);
    vrule(c, lx, ly, lh);
    if (g.view_mode == VIEW_ICONS) paint_icons(c, lx, ly, lw, lh);
    else paint_details(c, lx, ly, lw, lh);
    if (preview_fits()) paint_preview(c, lx + lw, ly, FM_PREVIEW_W, lh);

    ui_draw_fill(c, 0, ch - FM_STATUS_H, cw, 1, TH->border);
    paint_status(c, cw, ch);

    if (g.menu_open) paint_menu(c, cw, ch);
    if (tip && !modal()) paint_tooltip(c, tip, cw);
}
