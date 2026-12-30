#include "Language.h"
#include "Settings_App.h"

#include "Clipboard.h"
#include "Process.h"
#include "Window.h"
#include "../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <stdio.h>
#include <string.h>

#define WINDOW_W      860u
#define WINDOW_H      580u
#define NAV_W         210
#define NAV_ROW_H     40
#define NAV_TOP       16
#define TITLE_H       64
#define SCROLL_STEP   48
#define HOT_MAX       96u
#define SWITCH_W      44
#define SWITCH_H      24
#define SLIDER_W      260
#define KNOB          16
#define FIELD_W       280
#define FIELD_H       34
#define BUTTON_MIN_W  96

typedef enum { HOT_CLICK = 0, HOT_SLIDER, HOT_FIELD, HOT_PAGE } hot_kind_t;

typedef struct {
    int32_t x, y, w, h;
    hot_kind_t kind;
    hot_action_t action;
    int32_t index;
    text_field_t *field;
} hot_t;

desktop_settings_t g_settings;

static struct {
    ui_app_t *app;
    page_id_t page;
    ui_scroll_t scroll;
    uint64_t page_changed_ms;
    int32_t content;
    int32_t view;

    ui_canvas_t *canvas;
    int32_t left, width, y;
    bool in_page;

    hot_t hot[HOT_MAX];
    uint32_t hot_count;
    int32_t mouse_x, mouse_y;
    bool mouse_inside;
    hot_t dragging;
    bool drag;
    text_field_t *focus;
} g;

static const ui_icon_t k_icons[PAGE_COUNT] = {
    [PAGE_DISPLAY] = UI_ICON_COMPUTER, [PAGE_LOOK] = UI_ICON_LOOK,
    [PAGE_SOUND] = UI_ICON_SOUND,      [PAGE_INPUT] = UI_ICON_KEYBOARD,
    [PAGE_TIME] = UI_ICON_CLOCK,       [PAGE_ACCOUNTS] = UI_ICON_PERSON,
    [PAGE_NETWORK] = UI_ICON_GLOBE,    [PAGE_STORAGE] = UI_ICON_DRIVE,
    [PAGE_ACCESS] = UI_ICON_ACCESS,    [PAGE_POWER] = UI_ICON_POWER,
    [PAGE_ABOUT] = UI_ICON_INFO,
};

const theme_t *theme_now(void)
{
    return &g.app->theme;
}

void settings_changed(void)
{
    (void)settings_save(&g_settings);
    settings_announce();
    ui_redraw();
}

void select_page_top(void)
{
    ui_scroll_reset(&g.scroll);
    g.focus = NULL;
}

void clear_field(text_field_t *field)
{
    memset(field->text, 0, sizeof(field->text));
    field->length = 0u;
}

void focus_field(text_field_t *field)
{
    g.focus = field;
}

static bool pointed(int32_t x, int32_t y, int32_t w, int32_t h)
{
    if (!g.mouse_inside || (g.in_page && g.mouse_y < TITLE_H)) return false;
    return g.mouse_x >= x && g.mouse_x < x + w && g.mouse_y >= y && g.mouse_y < y + h;
}

static void add_hot(hot_t hot)
{
    if (g.hot_count < HOT_MAX) g.hot[g.hot_count++] = hot;
}

static void label_at(int32_t x, int32_t y, int32_t h, const char *text, float size,
                     uint32_t color, int32_t width)
{
    ui_draw_label(g.canvas, x, y, h, text, size, color, width, TEXT_WEIGHT_REGULAR);
}

static int32_t next_row(int32_t height)
{
    const int32_t y = g.y;
    g.y += height;
    return y;
}

static void labels(int32_t y, const char *label, const char *detail, int32_t width)
{
    const theme_t *t = theme_now();
    if (detail == NULL || detail[0] == '\0') {
        label_at(g.left + 16, y, ROW_HEIGHT - 4, label, THEME_FONT_BODY, t->text, width);
        return;
    }
    ui_draw_text(g.canvas, g.left + 16, y + 7, label, THEME_FONT_BODY, t->text, width);
    ui_draw_text(g.canvas, g.left + 16, y + 27, detail, THEME_FONT_SMALL, t->text_dim, width);
}

static void row_back(int32_t y, bool hover)
{
    const theme_t *t = theme_now();
    ui_draw_round(g.canvas, g.left, y, g.width, ROW_HEIGHT - 4, THEME_RADIUS,
                  hover ? color_mix(t->surface, t->text, THEME_HOVER_PCT) : t->surface);
}

void row_heading(const char *text)
{
    const int32_t y = next_row(40);
    ui_draw_text_weight(g.canvas, g.left, y + 16, text, THEME_FONT_BODY, theme_now()->text,
                        g.width, TEXT_WEIGHT_SEMIBOLD);
}

void row_note(const char *text, bool error)
{
    if (text == NULL || text[0] == '\0') return;
    const int32_t y = next_row(28);
    ui_draw_text(g.canvas, g.left, y + 4, text, THEME_FONT_SMALL,
                 error ? theme_now()->danger : theme_now()->text_dim, g.width);
}

void row_text(const char *label, const char *value)
{
    const int32_t y = next_row(ROW_HEIGHT);
    row_back(y, false);
    labels(y, label, NULL, g.width / 3);
    label_at(g.left + g.width / 3, y, ROW_HEIGHT - 4, value, THEME_FONT_BODY,
             theme_now()->text_dim, g.width * 2 / 3 - 16);
}

typedef struct {
    hot_action_t  action;
    const char   *label;
    float         from, to;
    uint64_t      start_ms;
    bool          init;
} knob_anim_t;

#define KNOB_ANIMS_MAX 32u

static knob_anim_t g_knobs[KNOB_ANIMS_MAX];
static uint32_t    g_knob_count;

static float knob_displayed(const knob_anim_t *k)
{
    const float t = ui_ease_in_out_cubic(ui_anim_progress(k->start_ms, 180u));
    return k->from + (k->to - k->from) * t;
}

static bool knob_animating(void)
{
    for (uint32_t i = 0u; i < g_knob_count; ++i) {
        if (g_knobs[i].init && ui_anim_progress(g_knobs[i].start_ms, 180u) < 1.0f)
            return true;
    }
    return false;
}

void row_switch(const char *label, const char *detail, bool on, hot_action_t action)
{
    const theme_t *t = theme_now();
    const int32_t y = next_row(ROW_HEIGHT);
    const int32_t h = ROW_HEIGHT - 4;
    row_back(y, pointed(g.left, y, g.width, h));
    labels(y, label, detail, g.width - SWITCH_W - 48);
    const int32_t x = g.left + g.width - 16 - SWITCH_W;
    const int32_t sy = y + (h - SWITCH_H) / 2;
    const float want = on ? 1.0f : 0.0f;
    knob_anim_t *k = NULL;
    for (uint32_t i = 0u; i < g_knob_count; ++i) {
        if (g_knobs[i].action == action && g_knobs[i].label == label) { k = &g_knobs[i]; break; }
    }
    if (!k && g_knob_count < KNOB_ANIMS_MAX) {
        k = &g_knobs[g_knob_count++];
        k->action = action;
        k->label = label;
        k->from = k->to = want;
        k->start_ms = ui_now_ms();
        k->init = true;
    }
    float shown = want;
    if (k) {
        if (k->to != want) {
            k->from = knob_displayed(k);
            k->to = want;
            k->start_ms = ui_now_ms();
        }
        shown = knob_displayed(k);
    }
    const int32_t kx = x + 4 + (int32_t)((float)(SWITCH_W - KNOB - 8) * shown + 0.5f);
    const uint32_t mix = (uint32_t)(shown * 100.0f + 0.5f);
    ui_draw_round(g.canvas, x, sy, SWITCH_W, SWITCH_H, SWITCH_H / 2,
                  color_mix(t->border, t->accent, mix));
    ui_draw_round(g.canvas, kx, sy + 4, KNOB, KNOB, KNOB / 2,
                  color_mix(t->surface, t->on_accent, mix));
    add_hot((hot_t){g.left, y, g.width, h, HOT_CLICK, action, 0, NULL});
}

void row_choice(const char *label, const char *detail, bool chosen,
                hot_action_t action, int32_t index)
{
    const theme_t *t = theme_now();
    const int32_t y = next_row(ROW_HEIGHT);
    const int32_t h = ROW_HEIGHT - 4;
    row_back(y, pointed(g.left, y, g.width, h));
    labels(y, label, detail, g.width - 72);
    if (chosen) {
        ui_draw_icon(g.canvas, g.left + g.width - 40, y + (h - 20) / 2, 20, UI_ICON_CHECK,
                     t->accent);
    }
    add_hot((hot_t){g.left, y, g.width, h, HOT_CLICK, action, index, NULL});
}

void row_actions(const char *label, const char *detail, const row_action_t *actions,
                 uint32_t count, int32_t index)
{
    const int32_t y = next_row(ROW_HEIGHT);
    const int32_t h = ROW_HEIGHT - 4;
    row_back(y, false);
    int32_t right = g.left + g.width - 12;
    for (uint32_t i = count; i-- > 0u;) {
        const int32_t needed = ui_button_width(actions[i].button, UI_ICON_NONE);
        const int32_t w = needed > BUTTON_MIN_W ? needed : BUTTON_MIN_W;
        const int32_t x = right - w;
        ui_draw_button(g.canvas, x, y + 6, w, h - 12, actions[i].button, UI_ICON_NONE,
                       UI_BUTTON_SOFT, true, pointed(x, y + 6, w, h - 12));
        add_hot((hot_t){x, y + 6, w, h - 12, HOT_CLICK, actions[i].action, index, NULL});
        right = x - 8;
    }
    labels(y, label, detail, right - g.left - 24);
}

void row_button(const char *label, const char *button, hot_action_t action, int32_t index)
{
    const row_action_t only = {button, action};
    row_actions(label, NULL, &only, 1u, index);
}

void row_slider(const char *label, uint32_t value, hot_action_t action)
{
    const theme_t *t = theme_now();
    const int32_t y = next_row(ROW_HEIGHT);
    const int32_t h = ROW_HEIGHT - 4;
    row_back(y, false);
    labels(y, label, NULL, g.width - SLIDER_W - 100);
    const int32_t x = g.left + g.width - SLIDER_W - 72;
    const int32_t mid = y + h / 2;
    const int32_t at = (SLIDER_W - KNOB) * (int32_t)value / 100;
    ui_draw_round(g.canvas, x, mid - 2, SLIDER_W, 4, 2, t->border);
    ui_draw_round(g.canvas, x, mid - 2, at + KNOB / 2, 4, 2, t->accent);
    ui_draw_round(g.canvas, x + at, mid - KNOB / 2, KNOB, KNOB, KNOB / 2, t->accent);
    char number[8];
    snprintf(number, sizeof(number), "%u", (unsigned)value);
    label_at(g.left + g.width - 52, y, h, number, THEME_FONT_BODY, t->text, 40);
    add_hot((hot_t){x, y, SLIDER_W, h, HOT_SLIDER, action, 0, NULL});
}

void row_field(const char *label, text_field_t *field)
{
    const theme_t *t = theme_now();
    const int32_t y = next_row(ROW_HEIGHT);
    const int32_t h = ROW_HEIGHT - 4;
    row_back(y, false);
    labels(y, label, NULL, g.width - FIELD_W - 40);
    const int32_t x = g.left + g.width - 12 - FIELD_W;
    const int32_t fy = y + (h - FIELD_H) / 2;
    const bool focused = g.focus == field;
    ui_draw_field(g.canvas, x, fy, FIELD_W, FIELD_H, THEME_RADIUS, focused);
    int32_t caret = x + 10;
    if (field->secret) {
        for (uint32_t i = 0u; i < field->length && caret < x + FIELD_W - 20; ++i, caret += 11) {
            ui_draw_round(g.canvas, caret, fy + FIELD_H / 2 - 3, 7, 7, 3, t->text);
        }
    } else {
        label_at(x + 10, fy, FIELD_H, field->text, THEME_FONT_BODY, t->text, FIELD_W - 20);
        caret += ui_text_width(field->text, THEME_FONT_BODY);
    }
    if (focused) ui_draw_fill(g.canvas, caret + 1, fy + 8, 2, FIELD_H - 16, t->accent);
    add_hot((hot_t){x, fy, FIELD_W, FIELD_H, HOT_FIELD, NULL, 0, field});
}

static void draw_nav(ui_canvas_t *c)
{
    const theme_t *t = theme_now();
    ui_draw_fill(c, 0, 0, NAV_W, c->h, t->surface);
    ui_draw_fill(c, NAV_W, 0, 1, c->h, t->border);
    for (int32_t i = 0; i < (int32_t)PAGE_COUNT; ++i) {
        const int32_t y = NAV_TOP + i * NAV_ROW_H;
        const bool chosen = (page_id_t)i == g.page;
        if (chosen || pointed(8, y, NAV_W - 16, NAV_ROW_H - 4)) {
            ui_draw_round(c, 8, y, NAV_W - 16, NAV_ROW_H - 4, THEME_RADIUS,
                          chosen ? t->accent_soft
                                 : color_mix(t->surface, t->text, THEME_HOVER_PCT));
        }
        ui_draw_icon(c, 20, y + (NAV_ROW_H - 4 - 20) / 2, 20, k_icons[i], t->text);
        ui_draw_label(c, 52, y, NAV_ROW_H - 4, page_title((page_id_t)i), THEME_FONT_BODY,
                      t->text, NAV_W - 64, chosen ? TEXT_WEIGHT_MEDIUM : TEXT_WEIGHT_REGULAR);
        add_hot((hot_t){8, y, NAV_W - 16, NAV_ROW_H - 4, HOT_PAGE, NULL, i, NULL});
    }
}

static int32_t scroll_most(void)
{
    return g.content > g.view ? g.content - g.view : 0;
}

static void clamp_scroll(void)
{
    ui_scroll_clamp(&g.scroll, (float)scroll_most());
}

static void on_paint(ui_widget_t *w, ui_canvas_t *c)
{
    (void)w;
    const theme_t *t = theme_now();
    g.hot_count = 0u;
    g.canvas = c;
    ui_draw_fill(c, 0, 0, c->w, c->h, t->bg);
    g.in_page = false;
    draw_nav(c);

    ui_canvas_t page = *c;
    const int32_t clip_top = c->oy + TITLE_H;
    const int32_t clip_left = c->ox + NAV_W + 1;
    if (page.cy0 < clip_top) page.cy0 = clip_top;
    if (page.cx0 < clip_left) page.cx0 = clip_left;
    g.canvas = &page;
    g.in_page = true;
    g.left = NAV_W + PAGE_MARGIN;
    g.width = c->w - NAV_W - PAGE_MARGIN * 2;
    g.view = c->h - TITLE_H;
    clamp_scroll();
    const int32_t scroll_off = ui_scroll_offset(&g.scroll);
    const float page_t = ui_ease_out_cubic(ui_anim_progress(g.page_changed_ms, 200u));
    const int32_t page_dy = (int32_t)((1.0f - page_t) * 14.0f + 0.5f);
    g.y = TITLE_H - scroll_off + page_dy;
    page_draw(g.page);
    g.content = g.y - page_dy + scroll_off - TITLE_H + PAGE_MARGIN;
    g.canvas = c;
    g.in_page = false;

    ui_draw_label(c, NAV_W + PAGE_MARGIN, 0, TITLE_H, page_title(g.page), THEME_FONT_TITLE,
                  t->text, c->w - NAV_W - PAGE_MARGIN, TEXT_WEIGHT_SEMIBOLD);
    if (g.content > g.view) {
        const int32_t bar = g.view * g.view / g.content;
        const int32_t at = (g.view - bar) * scroll_off / (g.content - g.view);
        ui_draw_round(c, c->w - 8, TITLE_H + at, 4, bar, 2, t->border);
    }
}

static const hot_t *hot_at(int32_t x, int32_t y)
{
    for (uint32_t i = g.hot_count; i-- > 0u;) {
        const hot_t *h = &g.hot[i];
        if (h->kind != HOT_PAGE && y < TITLE_H) continue;
        if (x >= h->x && x < h->x + h->w && y >= h->y && y < h->y + h->h) return h;
    }
    return NULL;
}

static void slide(const hot_t *h, int32_t x)
{
    int32_t value = (x - h->x - KNOB / 2) * 100 / (h->w - KNOB);
    if (value < 0) value = 0;
    if (value > 100) value = 100;
    h->action(value);
}

static void on_pointer(ui_widget_t *w, const ui_pointer_t *p)
{
    (void)w;
    g.mouse_x = p->x;
    g.mouse_y = p->y;
    g.mouse_inside = p->inside;
    if (p->wheel != 0 && p->x > NAV_W) {
        (void)ui_scroll_to(&g.scroll,
                           g.scroll.target - (float)p->wheel * (float)SCROLL_STEP,
                           (float)scroll_most());
    }
    if ((p->pressed & INPUT_MOUSE_BTN_LEFT) != 0u) {
        const hot_t *h = hot_at(p->x, p->y);
        g.focus = NULL;
        if (h != NULL) {
            const hot_t hit = *h;
            if (hit.kind == HOT_PAGE) {
                g.page = (page_id_t)hit.index;
                g.page_changed_ms = ui_now_ms();
                select_page_top();
                page_opened(g.page);
            } else if (hit.kind == HOT_FIELD) {
                g.focus = hit.field;
            } else if (hit.kind == HOT_SLIDER) {
                g.dragging = hit;
                g.drag = true;
                slide(&hit, p->x);
            } else {
                (void)settings_load(&g_settings);
                hit.action(hit.index);
            }
        }
    } else if (g.drag && (p->buttons & INPUT_MOUSE_BTN_LEFT) != 0u) {
        slide(&g.dragging, p->x);
    }
    if ((p->released & INPUT_MOUSE_BTN_LEFT) != 0u) g.drag = false;
    ui_redraw();
}

static void focus_next(void)
{
    text_field_t *first = NULL;
    bool take = false;
    for (uint32_t i = 0u; i < g.hot_count; ++i) {
        if (g.hot[i].kind != HOT_FIELD) continue;
        if (first == NULL) first = g.hot[i].field;
        if (take) {
            g.focus = g.hot[i].field;
            return;
        }
        take = g.hot[i].field == g.focus;
    }
    g.focus = first;
}

static void press_next(void)
{
    for (uint32_t i = 0u; i + 1u < g.hot_count; ++i) {
        if (g.hot[i].kind != HOT_FIELD || g.hot[i].field != g.focus) continue;
        const hot_t next = g.hot[i + 1u];
        if (next.kind == HOT_FIELD) {
            g.focus = next.field;
        } else if (next.kind == HOT_CLICK) {
            (void)settings_load(&g_settings);
            next.action(next.index);
        }
        return;
    }
}

static bool on_key(const input_keyboard_event_t *event)
{
    if (event->keycode == KEY_TAB) {
        focus_next();
        return true;
    }
    if (event->keycode == KEY_PAGEDOWN || event->keycode == KEY_PAGEUP) {
        const int32_t step = event->keycode == KEY_PAGEDOWN ? g.view / 2 : -g.view / 2;
        (void)ui_scroll_to(&g.scroll, g.scroll.target + (float)step, (float)scroll_most());
        return true;
    }
    if (g.focus == NULL) return false;
    if (event->keycode == KEY_ENTER || event->ascii == '\r' || event->ascii == '\n') {
        press_next();
        return true;
    }
    if (event->keycode == KEY_BACKSPACE) {
        if (g.focus->length != 0u) g.focus->text[--g.focus->length] = '\0';
        return true;
    }
    if (event->keycode == KEY_V && (event->modifiers & INPUT_KBD_MOD_CTRL) != 0u) {
        char text[FIELD_MAX];
        if (clipboard_get_line(text, FIELD_MAX - g.focus->length)) {
            const size_t size = strlen(text);
            memcpy(&g.focus->text[g.focus->length], text, size + 1u);
            g.focus->length += (uint32_t)size;
        }
        return true;
    }
    if (event->ascii >= 32u && event->ascii < 127u && g.focus->length + 1u < FIELD_MAX) {
        g.focus->text[g.focus->length++] = (char)event->ascii;
        g.focus->text[g.focus->length] = '\0';
        return true;
    }
    return false;
}

static void app_tick(void)
{
    pages_tick();
    bool moving = ui_scroll_step(&g.scroll, ui_now_ms());
    if (ui_anim_progress(g.page_changed_ms, 200u) < 1.0f) moving = true;
    if (knob_animating()) moving = true;
    if (moving) ui_redraw();
}

void _start(void)
{
    (void)settings_load(&g_settings);
    g.app = ui_create(WINDOW_W, WINDOW_H, TR("設定"));
    if (g.app == NULL) process_exit(1);
    ui_canvas(g.app->root, on_paint, on_pointer, NULL);
    g.app->on_key = on_key;
    g.app->on_tick = app_tick;
    char wanted[16];
    if (process_get_launch_argument(wanted, sizeof(wanted)) > 0 &&
        wanted[0] >= '0' && wanted[0] < '0' + (char)PAGE_COUNT) {
        g.page = (page_id_t)(wanted[0] - '0');
    }
    page_opened(g.page);
    ui_run();
}
