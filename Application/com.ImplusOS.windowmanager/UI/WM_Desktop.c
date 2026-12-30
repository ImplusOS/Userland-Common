#include "WM_Desktop.h"

#include "WM_DesktopItems.h"
#include "WM_Icons.h"
#include "WM_Menu.h"
#include "WM_Notification.h"
#include "WM_Taskbar.h"

#include "../Animation/WM_Animation.h"
#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Gpu.h"
#include "../Compositor/WM_Raster.h"
#include "../Core/WM_Assets.h"
#include "../Font/WM_Font.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"
#include "../../../../Userland/API/Source/Clipboard.h"
#include "../../../../Userland/API/Source/File.h"
#include "../../../../Userland/API/Source/FileTasks.h"
#include "../../../../Userland/API/Source/Language.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Userland/API/Source/Session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define FILES_APP    "/Userland/com.ImplusOS.filemanager/com.ImplusOS.filemanager.ELF"
#define SETTINGS_APP "/Userland/com.ImplusOS.settings/com.ImplusOS.settings.ELF"
#define TERMINAL_APP "/Userland/Terminal/Terminal.ELF"
#define OPEN_APP     "/Userland/XdgOpen/XdgOpen.ELF"
#define SETTINGS_PAGE_SCREEN "0"
#define SETTINGS_PAGE_LOOK   "1"

#define CELL_W          WM_PX(96)
#define CELL_H          WM_PX(100)
#define MARGIN          WM_PX(12)
#define ICON_TOP        WM_PX(8)
#define ICON_SIZE       WM_PX(44)
#define LABEL_TOP       (ICON_TOP + ICON_SIZE + WM_PX(5))
#define LABEL_LINE      WM_PX(16)
#define LABEL_PAD       WM_PX(4)
#define LABEL_LINES     2u
#define LABEL_WEIGHT    TEXT_WEIGHT_MEDIUM
#define EDIT_H          WM_PX(24)
#define EDIT_W_MAX      WM_PX(280)
#define SPILL           WM_PX(100)

#define VEIL_HOVER      0x24FFFFFFu
#define VEIL_SELECTED   0x47FFFFFFu
#define EDGE_SELECTED   0x80FFFFFFu
#define VEIL_BAND       0x2EFFFFFFu
#define EDGE_BAND       0xB3FFFFFFu
#define LABEL_INK       0xFFFFFFFFu
#define LABEL_SHADOW    0x59000000u
#define DRAGGED_OPACITY 160u

#define DRAG_START      WM_PX(5)
#define DOUBLE_CLICK_MS 400u
#define POLL_MS         2000u
#define POLL_SOON_MS    250u
#define POLL_SOON_FOR   4000u
#define TRIES_MAX       1000u

typedef enum { GRAB_NONE = 0, GRAB_ITEM, GRAB_MOVE, GRAB_BAND } grab_t;

typedef enum {
    CMD_OPEN = 1, CMD_SHOW_IN_FILES, CMD_CUT, CMD_COPY, CMD_PASTE, CMD_RENAME, CMD_TRASH,
    CMD_TAKE_OFF, CMD_NEW_FOLDER, CMD_NEW_FILE, CMD_ARRANGE, CMD_SHOW_HIDDEN, CMD_REFRESH,
    CMD_TERMINAL, CMD_LOOK, CMD_SCREEN,
} command_t;

static struct {
    bool     loaded;
    int32_t  hover;
    int32_t  focus;
    int32_t  target;
    grab_t   grab;
    bool     deselect;
    int32_t  start_x, start_y, x, y;
    int32_t  clicked;
    uint64_t clicked_ms;
    uint64_t polled_ms;
    uint64_t busy_until_ms;
} g = { .hover = -1, .focus = -1, .target = -1, .clicked = -1 };

static struct {
    bool     active;
    int32_t  item;
    uint32_t length, caret, marked;
    char     text[WM_DESKTOP_NAME_MAX];
} g_edit = { .item = -1 };

static wm_rect_t screen_rect(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static void damage(wm_state_t *state, wm_rect_t rect)
{
    rect = wm_rect_intersection(rect, screen_rect(state));
    if (rect.w == 0u || rect.h == 0u) return;
    wm_region_add(&state->compositor.damage, rect, screen_rect(state));
    wm_gpu_desktop_changed(rect);
}

static wm_rect_t cell_rect(int32_t column, int32_t row)
{
    return (wm_rect_t){MARGIN + column * CELL_W, MARGIN + row * CELL_H,
                       (uint32_t)CELL_W, (uint32_t)CELL_H};
}

static wm_rect_t item_rect(const wm_desktop_item_t *item)
{
    if (item->column < 0) return (wm_rect_t){0, 0, 0u, 0u};
    return cell_rect(item->column, item->row);
}

static wm_rect_t moved(wm_rect_t rect, int32_t dx, int32_t dy)
{
    return (wm_rect_t){rect.x + dx, rect.y + dy, rect.w, rect.h};
}

static void damage_item(wm_state_t *state, int32_t index)
{
    const wm_desktop_item_t *item = index < 0 ? NULL : wm_desktop_items_at((uint32_t)index);
    if (!item || item->column < 0) return;
    wm_rect_t rect = item_rect(item);
    if (g_edit.active && g_edit.item == index) {
        rect.x -= SPILL;
        rect.w += (uint32_t)SPILL * 2u;
    }
    damage(state, rect);
}

static void grid_size(const wm_state_t *state, uint32_t *columns, uint32_t *rows)
{
    const wm_rect_t dock = wm_taskbar_rect(state);
    const int32_t width = (int32_t)state->compositor.framebuffer_width - MARGIN * 2;
    const int32_t height = dock.y - MARGIN * 2;
    *columns = width > CELL_W ? (uint32_t)(width / CELL_W) : 1u;
    *rows = height > CELL_H ? (uint32_t)(height / CELL_H) : 1u;
}

static void fit_grid(const wm_state_t *state)
{
    static uint32_t fitted_columns, fitted_rows;
    uint32_t columns, rows;
    grid_size(state, &columns, &rows);
    if (columns == fitted_columns && rows == fitted_rows) return;
    fitted_columns = columns;
    fitted_rows = rows;
    (void)wm_desktop_items_fit(columns, rows);
}

static void load_once(const wm_state_t *state)
{
    if (!g.loaded) {
        g.loaded = true;
        wm_desktop_items_load(state);
    }
    fit_grid(state);
}

static void forget_items(void)
{
    g.hover = g.focus = g.target = g.clicked = -1;
    g.grab = GRAB_NONE;
}

void wm_desktop_refresh(wm_state_t *state)
{
    load_once(state);
    damage(state, screen_rect(state));
}

static void reload(wm_state_t *state)
{
    char edited[WM_DESKTOP_PATH_MAX] = "";
    if (g_edit.active)
        snprintf(edited, sizeof(edited), "%s", wm_desktop_items_at((uint32_t)g_edit.item)->path);
    wm_desktop_items_load(state);
    forget_items();
    if (g_edit.active) {
        g_edit.item = wm_desktop_items_find(edited);
        g_edit.active = g_edit.item >= 0;
    }
    damage(state, screen_rect(state));
}

static void stop_edit(wm_state_t *state, bool keep);

static void expect_change(void)
{
    g.polled_ms = 0u;
    g.busy_until_ms = get_uptime_ms() + POLL_SOON_FOR;
}

bool wm_desktop_poll(wm_state_t *state, uint64_t now_ms)
{
    if (g.loaded && g.grab == GRAB_NONE && !state->settings.reduce_motion) {
        bool animating = false;
        for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
            const wm_desktop_item_t *item = wm_desktop_items_at(i);
            if (item->appeared_ms != 0u &&
                wm_anim_progress(state, item->appeared_ms, 260u, now_ms) < 1.0f) {
                damage_item(state, (int32_t)i);
                animating = true;
            }
        }
        if (animating) return true;
    }
    if (g_edit.active && state->scene.focused_id != 0u) stop_edit(state, true);
    const uint64_t wait = now_ms < g.busy_until_ms ? POLL_SOON_MS : POLL_MS;
    if (!g.loaded || g.grab != GRAB_NONE || now_ms - g.polled_ms < wait) return false;
    g.polled_ms = now_ms;
    if (!wm_desktop_items_changed()) return false;
    reload(state);
    return true;
}

static uint32_t selected_count(void)
{
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i)
        count += wm_desktop_items_at(i)->selected ? 1u : 0u;
    return count;
}

static void select_item(wm_state_t *state, int32_t index, bool on)
{
    wm_desktop_item_t *item = index < 0 ? NULL : wm_desktop_items_at((uint32_t)index);
    if (!item || item->selected == on) return;
    item->selected = on;
    damage_item(state, index);
}

static void select_all(wm_state_t *state, bool on)
{
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) select_item(state, (int32_t)i, on);
}

static void select_only(wm_state_t *state, int32_t index)
{
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i)
        select_item(state, (int32_t)i, (int32_t)i == index);
    g.focus = index;
}

static bool inside(wm_rect_t r, int32_t x, int32_t y)
{
    return x >= r.x && y >= r.y && x < r.x + (int32_t)r.w && y < r.y + (int32_t)r.h;
}

static int32_t item_at(const wm_state_t *state, int32_t x, int32_t y)
{
    load_once(state);
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        if (item->column >= 0 && inside(item_rect(item), x, y)) return (int32_t)i;
    }
    return -1;
}

static wm_icon_kind_t vector_icon(const wm_desktop_item_t *item)
{
    switch (item->kind) {
    case WM_DESKTOP_TRASH:  return WM_ICON_TRASH;
    case WM_DESKTOP_FOLDER: return WM_ICON_FOLDER;
    case WM_DESKTOP_APP:    return WM_ICON_APPS;
    default:                break;
    }
    switch (item->file_kind) {
    case FILE_KIND_IMAGE:      return WM_ICON_IMAGE;
    case FILE_KIND_WIN_EXE:
    case FILE_KIND_WIN_MSI:    return WM_ICON_PROGRAM;
    case FILE_KIND_WIN_BATCH:  return WM_ICON_TERMINAL;
    case FILE_KIND_NATIVE_APP: return WM_ICON_APPS;
    case FILE_KIND_ARCHIVE:    return WM_ICON_ARCHIVE;
    default:                   return WM_ICON_DOC;
    }
}

static uint32_t fade(uint32_t color, uint32_t opacity)
{
    return (color & 0x00FFFFFFu) | (((color >> 24) * opacity / 255u) << 24);
}

static void draw_tinted(wm_canvas_t *canvas, wm_rect_t box, wm_icon_kind_t kind,
                        uint32_t color, uint32_t opacity)
{
    wm_icon_draw(canvas, (wm_rect_t){box.x, box.y + WM_PX(1), box.w, box.h}, kind,
                 fade(LABEL_SHADOW, opacity));
    wm_icon_draw(canvas, box, kind, fade(color, opacity));
}

static void draw_icon(wm_state_t *state, wm_canvas_t *canvas, const wm_desktop_item_t *item,
                      wm_rect_t cell, uint32_t opacity, float scale)
{
    const uint32_t size = (uint32_t)((float)ICON_SIZE * scale + 0.5f);
    const wm_rect_t box = {cell.x + (CELL_W - (int32_t)size) / 2,
                           cell.y + ICON_TOP + (ICON_SIZE - (int32_t)size) / 2,
                           size, size};
    const wm_launcher_app_t *app = wm_desktop_item_app(state, item);
    if (app && app->icon_pixels) {
        wm_canvas_blit_scaled(canvas, box, app->icon_pixels, app->icon_width, app->icon_height,
                              (uint8_t)opacity, THEME_RADIUS);
        return;
    }
    const wm_icon_kind_t kind = app && app->vector_icon >= 0
                                    ? (wm_icon_kind_t)app->vector_icon : vector_icon(item);
    const uint32_t color = wm_desktop_item_is_file(item) && !app
                               ? file_kind_color(item->file_kind, LABEL_INK) : LABEL_INK;
    draw_tinted(canvas, box, kind, color, opacity);
}

typedef struct {
    char     text[LABEL_LINES][WM_DESKTOP_NAME_MAX + 4u];
    uint32_t count;
} label_t;

static size_t fitting_bytes(wm_state_t *state, const char *text, uint32_t width)
{
    char part[8];
    uint32_t used = 0u;
    const char *at = text;
    size_t after_space = 0u;
    while (*at) {
        const char *next = at;
        (void)text_next_codepoint(&next);
        const size_t length = wm_min_u32((uint32_t)(next - at), sizeof(part) - 1u);
        memcpy(part, at, length);
        part[length] = '\0';
        used += wm_font_measure_weight(&state->font, part, THEME_FONT_SMALL, LABEL_WEIGHT);
        if (used > width) return after_space ? after_space : (size_t)(at - text);
        at = next;
        if (part[0] == ' ' || part[0] == '-' || part[0] == '_') after_space = (size_t)(at - text);
    }
    return (size_t)(at - text);
}

static void trim_to_width(wm_state_t *state, char *text, size_t capacity, uint32_t width)
{
    size_t length = strlen(text);
    if (wm_font_measure_weight(&state->font, text, THEME_FONT_SMALL, LABEL_WEIGHT) <= width) return;
    while (length != 0u) {
        do --length; while (length != 0u && ((uint8_t)text[length] & 0xC0u) == 0x80u);
        if (length + 4u > capacity) continue;
        memcpy(text + length, "…", 4u);
        if (wm_font_measure_weight(&state->font, text, THEME_FONT_SMALL, LABEL_WEIGHT) <= width)
            return;
    }
}

static void split_label(wm_state_t *state, const char *text, label_t *out)
{
    const uint32_t width = (uint32_t)(CELL_W - LABEL_PAD * 2);
    out->count = 0u;
    while (*text && out->count < LABEL_LINES) {
        char *line = out->text[out->count];
        const bool last = out->count + 1u == LABEL_LINES;
        size_t take = last ? strlen(text) : fitting_bytes(state, text, width);
        if (take == 0u) take = strlen(text);
        take = take < WM_DESKTOP_NAME_MAX ? take : WM_DESKTOP_NAME_MAX - 1u;
        memcpy(line, text, take);
        line[take] = '\0';
        if (last) trim_to_width(state, line, sizeof(out->text[0]), width);
        text += take;
        ++out->count;
    }
}

static void draw_label(wm_state_t *state, wm_canvas_t *canvas, const wm_desktop_item_t *item,
                       wm_rect_t cell, uint32_t opacity)
{
    static const struct { int8_t x, y; } shadow[] = {
        {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, 2}, {1, 2}, {0, 2},
    };
    label_t label;
    split_label(state, wm_desktop_item_label(state, item), &label);
    for (uint32_t line = 0u; line < label.count; ++line) {
        const char *text = label.text[line];
        const uint32_t width = wm_font_measure_weight(&state->font, text, THEME_FONT_SMALL,
                                                      LABEL_WEIGHT);
        const int32_t x = cell.x + (CELL_W - (int32_t)width) / 2;
        const int32_t y = cell.y + LABEL_TOP + (int32_t)line * LABEL_LINE;
        for (uint32_t i = 0u; i < sizeof(shadow) / sizeof(shadow[0]); ++i) {
            wm_font_draw_weight(&state->font, canvas, x + shadow[i].x, y + shadow[i].y, text,
                                fade(LABEL_SHADOW, opacity), THEME_FONT_SMALL, 0u, LABEL_WEIGHT);
        }
        wm_font_draw_weight(&state->font, canvas, x, y, text, fade(LABEL_INK, opacity),
                            THEME_FONT_SMALL, 0u, LABEL_WEIGHT);
    }
}

static wm_rect_t edit_rect(wm_state_t *state, const wm_desktop_item_t *item)
{
    const wm_rect_t cell = item_rect(item);
    const uint32_t text = wm_font_measure(&state->font, g_edit.text, THEME_FONT_SMALL);
    const int32_t width = wm_min_i32(wm_max_i32((int32_t)text + WM_PX(24), CELL_W), EDIT_W_MAX);
    const int32_t x = wm_max_i32(cell.x + (CELL_W - width) / 2, WM_PX(4));
    return (wm_rect_t){x, cell.y + LABEL_TOP - WM_PX(3), (uint32_t)width, (uint32_t)EDIT_H};
}

static uint32_t width_before(wm_state_t *state, uint32_t bytes)
{
    char part[WM_DESKTOP_NAME_MAX];
    memcpy(part, g_edit.text, bytes);
    part[bytes] = '\0';
    return wm_font_measure(&state->font, part, THEME_FONT_SMALL);
}

static int32_t edit_shift(wm_state_t *state, wm_rect_t box)
{
    const int32_t room = (int32_t)box.w - WM_PX(16);
    const int32_t caret = (int32_t)width_before(state, g_edit.caret);
    return caret > room ? caret - room : 0;
}

wm_rect_t wm_desktop_caret(wm_state_t *state)
{
    const wm_desktop_item_t *item = g_edit.active
        ? wm_desktop_items_at((uint32_t)g_edit.item) : NULL;
    if (!item) return (wm_rect_t){0, 0, 0u, 0u};
    const wm_rect_t box = edit_rect(state, item);
    return (wm_rect_t){box.x + WM_PX(8) + (int32_t)width_before(state, g_edit.caret) -
                           edit_shift(state, box),
                       box.y + WM_PX(4), WM_PX(1u), box.h - WM_PX(8u)};
}

static void draw_edit(wm_state_t *state, wm_canvas_t *canvas, const wm_desktop_item_t *item)
{
    const theme_t *th = &state->theme.color;
    const wm_rect_t box = edit_rect(state, item);
    wm_canvas_fill_rounded(canvas, box, THEME_RADIUS_SMALL, th->surface);
    wm_canvas_stroke_rounded(canvas, box, THEME_RADIUS_SMALL, WM_PX(2u), th->accent);
    const wm_rect_t old = canvas->clip;
    const int32_t pad = WM_PX(8);
    wm_canvas_set_clip(canvas, wm_rect_intersection(old,
        (wm_rect_t){box.x + WM_PX(4), box.y, box.w - WM_PX(8u), box.h}));
    const int32_t x = box.x + pad - edit_shift(state, box);
    if (g_edit.marked != 0u) {
        wm_canvas_fill(canvas, (wm_rect_t){x, box.y + WM_PX(4), width_before(state, g_edit.marked),
                                           box.h - WM_PX(8u)}, th->accent_soft);
    }
    wm_font_draw(&state->font, canvas, x, box.y + (EDIT_H - (int32_t)THEME_FONT_SMALL) / 2,
                 g_edit.text, th->text, THEME_FONT_SMALL, 0u);
    if (g_edit.marked == 0u) wm_canvas_fill(canvas, wm_desktop_caret(state), th->accent);
    wm_canvas_set_clip(canvas, old);
}

static wm_rect_t band_rect(void)
{
    const int32_t x0 = wm_min_i32(g.start_x, g.x), x1 = wm_max_i32(g.start_x, g.x);
    const int32_t y0 = wm_min_i32(g.start_y, g.y), y1 = wm_max_i32(g.start_y, g.y);
    return (wm_rect_t){x0, y0, (uint32_t)(x1 - x0) + 1u, (uint32_t)(y1 - y0) + 1u};
}

static void draw_item(wm_state_t *state, wm_canvas_t *canvas, uint32_t index)
{
    const wm_desktop_item_t *item = wm_desktop_items_at(index);
    const wm_rect_t cell = item_rect(item);
    const bool editing = g_edit.active && g_edit.item == (int32_t)index;
    wm_rect_t reach = cell;
    if (editing) reach = (wm_rect_t){cell.x - SPILL, cell.y, cell.w + (uint32_t)SPILL * 2u, cell.h};
    if (cell.w == 0u || !wm_rect_intersects(reach, canvas->clip)) return;
    const bool lifted = g.grab == GRAB_MOVE && item->selected;
    const wm_rect_t plate = {cell.x + WM_PX(2), cell.y + WM_PX(2),
                             cell.w - WM_PX(4u), cell.h - WM_PX(4u)};
    if (!lifted && (item->selected || g.target == (int32_t)index)) {
        wm_canvas_fill_rounded(canvas, plate, THEME_RADIUS, VEIL_SELECTED);
        wm_canvas_stroke_rounded(canvas, plate, THEME_RADIUS, 1u, EDGE_SELECTED);
    } else if (!lifted && g.hover == (int32_t)index) {
        wm_canvas_fill_rounded(canvas, plate, THEME_RADIUS, VEIL_HOVER);
    }
    float appear = 1.0f;
    if (item->appeared_ms != 0u && !state->settings.reduce_motion)
        appear = wm_ease_out_cubic(wm_anim_progress(state, item->appeared_ms, 260u,
                                                    get_uptime_ms()));
    const uint32_t opacity = (uint32_t)((lifted ? DRAGGED_OPACITY / 2u : 255u) * appear);
    draw_icon(state, canvas, item, cell, opacity, 0.82f + 0.18f * appear);
    if (editing) draw_edit(state, canvas, item);
    else draw_label(state, canvas, item, cell, opacity);
}

void wm_desktop_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state || !canvas) return;
    load_once(state);
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) draw_item(state, canvas, i);
    if (g.grab == GRAB_MOVE) {
        for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
            const wm_desktop_item_t *item = wm_desktop_items_at(i);
            if (!item->selected || item->column < 0) continue;
            const wm_rect_t cell = moved(item_rect(item), g.x - g.start_x, g.y - g.start_y);
            if (!wm_rect_intersects(cell, canvas->clip)) continue;
            draw_icon(state, canvas, item, cell, DRAGGED_OPACITY, 1.0f);
            draw_label(state, canvas, item, cell, DRAGGED_OPACITY);
        }
    } else if (g.grab == GRAB_BAND) {
        wm_canvas_fill_rounded(canvas, band_rect(), THEME_RADIUS_SMALL, VEIL_BAND);
        wm_canvas_stroke_rounded(canvas, band_rect(), THEME_RADIUS_SMALL, 1u, EDGE_BAND);
    }
}

static void tell(wm_state_t *state, const char *title, const char *text)
{
    wm_notification_add(state, title, text);
}

static void spawn(wm_state_t *state, const char *program, const char *argument)
{
    const int32_t pid = argument && argument[0] ? process_spawn_with_arg(program, argument)
                                                : process_spawn(program);
    if (pid < 0) tell(state, TR("起動できませんでした"), program);
}

static void open_item(wm_state_t *state, const wm_desktop_item_t *item)
{
    if (item->entry) {
        if (wm_assets_launch(item->entry) < 0)
            tell(state, TR("起動できませんでした"), item->entry->name);
        return;
    }
    switch (item->kind) {
    case WM_DESKTOP_APP:   spawn(state, item->path, item->argument); break;
    case WM_DESKTOP_TRASH:
    case WM_DESKTOP_FOLDER: spawn(state, FILES_APP, item->path); break;
    default:               spawn(state, OPEN_APP, item->path); break;
    }
}

static void open_selected(wm_state_t *state)
{
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i)
        if (wm_desktop_items_at(i)->selected) open_item(state, wm_desktop_items_at(i));
}

static void for_selected_files(wm_state_t *state,
                               void (*each)(wm_state_t *state, const wm_desktop_item_t *item))
{
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        if (item->selected && wm_desktop_item_is_file(item)) each(state, item);
    }
    expect_change();
}

static void trash_one(wm_state_t *state, const wm_desktop_item_t *item)
{
    char argument[WM_DESKTOP_PATH_MAX + sizeof(FM_TASK_TRASH)];
    snprintf(argument, sizeof(argument), "%s%s", FM_TASK_TRASH, item->path);
    spawn(state, FILES_APP, argument);
}

static bool exists(const char *path)
{
    file_stat_t info;
    return file_stat(path, &info) >= 0 && info.exists;
}

static const char *g_move_into;

static void move_one(wm_state_t *state, const wm_desktop_item_t *item)
{
    char target[WM_DESKTOP_PATH_MAX * 2u];
    if (strcmp(item->path, g_move_into) == 0) return;
    snprintf(target, sizeof(target), "%s/%s", g_move_into, item->name);
    if (exists(target)) tell(state, TR("移動できませんでした"), TR("同じ名前の項目があります。"));
    else if (file_rename(item->path, target) < 0) tell(state, TR("移動できませんでした"), item->name);
}

static void take_off_selected(wm_state_t *state)
{
    for (;;) {
        const wm_desktop_item_t *found = NULL;
        for (uint32_t i = 0u; i < wm_desktop_items_count() && !found; ++i) {
            const wm_desktop_item_t *item = wm_desktop_items_at(i);
            if (item->selected && !wm_desktop_item_is_file(item)) found = item;
        }
        if (!found) break;
        const wm_desktop_item_t item = *found;
        wm_desktop_remove_app(state, item.kind == WM_DESKTOP_APP ? item.path : NULL, item.argument);
    }
    forget_items();
    damage(state, screen_rect(state));
}

static void clipboard_put(bool cut)
{
    char path[SESSION_PATH_MAX];
    if (!session_runtime_path(CLIPBOARD_FILES_NAME, path, sizeof(path))) return;
    clipboard_clear();
    (void)file_unlink(path);
    const int32_t fd = file_creat(path);
    if (fd < 0) return;
    const char *verb = cut ? "cut\n" : "copy\n";
    (void)file_write(fd, verb, strlen(verb));
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        if (!item->selected || !wm_desktop_item_is_file(item)) continue;
        (void)file_write(fd, item->path, strlen(item->path));
        (void)file_write(fd, "\n", 1u);
    }
    file_close(fd);
}

static bool clipboard_has_files(void)
{
    char path[SESSION_PATH_MAX];
    bool text = false, png = false;
    (void)clipboard_offers(&text, &png);
    return png || (session_runtime_path(CLIPBOARD_FILES_NAME, path, sizeof(path)) && exists(path));
}

static void paste(wm_state_t *state)
{
    char argument[WM_DESKTOP_PATH_MAX + sizeof(FM_TASK_PASTE)];
    snprintf(argument, sizeof(argument), "%s%s", FM_TASK_PASTE, wm_desktop_folder());
    spawn(state, FILES_APP, argument);
    expect_change();
}

static void start_edit(wm_state_t *state, int32_t index)
{
    const wm_desktop_item_t *item = index < 0 ? NULL : wm_desktop_items_at((uint32_t)index);
    if (!item || item->column < 0 || !wm_desktop_item_is_file(item)) return;
    select_only(state, index);
    g_edit.active = true;
    g_edit.item = index;
    snprintf(g_edit.text, sizeof(g_edit.text), "%s", item->name);
    g_edit.length = (uint32_t)strlen(g_edit.text);
    const char *dot = item->kind == WM_DESKTOP_FILE ? strrchr(item->name, '.') : NULL;
    g_edit.caret = dot && dot != item->name ? (uint32_t)(dot - item->name) : g_edit.length;
    g_edit.marked = g_edit.caret;
    damage_item(state, index);
}

static void stop_edit(wm_state_t *state, bool keep)
{
    if (!g_edit.active) return;
    damage_item(state, g_edit.item);
    const wm_desktop_item_t *item = wm_desktop_items_at((uint32_t)g_edit.item);
    g_edit.active = false;
    if (!keep || g_edit.length == 0u || strcmp(g_edit.text, item->name) == 0) return;
    char target[WM_DESKTOP_PATH_MAX * 2u];
    snprintf(target, sizeof(target), "%s/%s", wm_desktop_folder(), g_edit.text);
    if (strchr(g_edit.text, '/') || strcmp(g_edit.text, ".") == 0 || strcmp(g_edit.text, "..") == 0) {
        tell(state, TR("名前を変更できませんでした"), TR("この名前は使えません。"));
    } else if (exists(target) && strcasecmp(g_edit.text, item->name) != 0) {
        tell(state, TR("名前を変更できませんでした"), TR("同じ名前の項目があります。"));
    } else if (file_rename(item->path, target) < 0) {
        tell(state, TR("名前を変更できませんでした"), item->name);
    } else {
        const int32_t column = item->column, row = item->row;
        reload(state);
        const int32_t renamed = wm_desktop_items_find(target);
        if (renamed < 0) return;
        const wm_desktop_item_t *now = wm_desktop_items_at((uint32_t)renamed);
        select_only(state, renamed);
        wm_desktop_items_move_selected(column - now->column, row - now->row);
        damage(state, screen_rect(state));
    }
}

static void create(wm_state_t *state, const char *name, const char *suffix, bool folder)
{
    char path[WM_DESKTOP_PATH_MAX];
    for (uint32_t i = 1u; i < TRIES_MAX; ++i) {
        if (i == 1u) snprintf(path, sizeof(path), "%s/%s%s", wm_desktop_folder(), name, suffix);
        else snprintf(path, sizeof(path), "%s/%s (%u)%s", wm_desktop_folder(), name, (unsigned)i, suffix);
        if (!exists(path)) break;
    }
    int32_t made = folder ? file_mkdir(path) : file_creat(path);
    if (made < 0) {
        tell(state, TR("作成できませんでした"), path);
        return;
    }
    if (!folder) file_close(made);
    reload(state);
    start_edit(state, wm_desktop_items_find(path));
}

static void run_command(wm_state_t *state, uint32_t command, uint32_t subject)
{
    (void)subject;
    switch ((command_t)command) {
    case CMD_OPEN:          open_selected(state); break;
    case CMD_SHOW_IN_FILES: {
        const wm_desktop_item_t *item = g.focus < 0 ? NULL : wm_desktop_items_at((uint32_t)g.focus);
        if (item) spawn(state, FILES_APP, item->kind == WM_DESKTOP_FILE ? item->path
                                                                        : wm_desktop_folder());
        break;
    }
    case CMD_CUT:           clipboard_put(true); break;
    case CMD_COPY:          clipboard_put(false); break;
    case CMD_PASTE:         paste(state); break;
    case CMD_RENAME:        start_edit(state, g.focus); break;
    case CMD_TRASH:         for_selected_files(state, trash_one); break;
    case CMD_TAKE_OFF:      take_off_selected(state); break;
    case CMD_NEW_FOLDER:    create(state, TR("新しいフォルダー"), "", true); break;
    case CMD_NEW_FILE:      create(state, TR("新しいテキスト ドキュメント"), ".txt", false); break;
    case CMD_ARRANGE:
        wm_desktop_items_arrange();
        damage(state, screen_rect(state));
        break;
    case CMD_SHOW_HIDDEN:
        wm_desktop_show_hidden(state);
        forget_items();
        damage(state, screen_rect(state));
        break;
    case CMD_REFRESH:       reload(state); break;
    case CMD_TERMINAL:      spawn(state, TERMINAL_APP, NULL); break;
    case CMD_LOOK:          spawn(state, SETTINGS_APP, SETTINGS_PAGE_LOOK); break;
    case CMD_SCREEN:        spawn(state, SETTINGS_APP, SETTINGS_PAGE_SCREEN); break;
    default:                break;
    }
}

static void open_background_menu(wm_state_t *state, int32_t x, int32_t y)
{
    wm_menu_item_t items[WM_MENU_ITEMS_MAX];
    uint32_t n = 0u;
    const bool no_folder = !exists(wm_desktop_folder());
    items[n++] = (wm_menu_item_t){TR("新しいフォルダー"), WM_ICON_NEW_FOLDER, CMD_NEW_FOLDER, no_folder, false, false};
    items[n++] = (wm_menu_item_t){TR("新しいテキスト ドキュメント"), WM_ICON_NEW_FILE, CMD_NEW_FILE, no_folder, false, false};
    items[n++] = (wm_menu_item_t){TR("貼り付け"), WM_ICON_PASTE, CMD_PASTE, no_folder || !clipboard_has_files(), false, false};
    items[n++] = (wm_menu_item_t){TR("アイコンの整列"), WM_ICON_GRID, CMD_ARRANGE, false, false, true};
    if (wm_desktop_any_hidden())
        items[n++] = (wm_menu_item_t){TR("外したアイコンを戻す"), WM_ICON_UNDO, CMD_SHOW_HIDDEN, false, false, false};
    items[n++] = (wm_menu_item_t){TR("最新の情報に更新"), WM_ICON_REFRESH, CMD_REFRESH, false, false, false};
    items[n++] = (wm_menu_item_t){TR("ターミナルを開く"), WM_ICON_TERMINAL, CMD_TERMINAL, false, false, true};
    items[n++] = (wm_menu_item_t){TR("ディスプレイの設定"), WM_ICON_SCREEN, CMD_SCREEN, false, false, true};
    items[n++] = (wm_menu_item_t){TR("壁紙と外観"), WM_ICON_LOOK, CMD_LOOK, false, false, false};
    wm_menu_open(state, x, y, items, n, run_command, 0u);
}

static void open_item_menu(wm_state_t *state, int32_t x, int32_t y)
{
    wm_menu_item_t items[WM_MENU_ITEMS_MAX];
    uint32_t n = 0u, files = 0u;
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        if (item->selected && wm_desktop_item_is_file(item)) ++files;
    }
    const uint32_t all = selected_count();
    items[n++] = (wm_menu_item_t){TR("開く"), WM_ICON_FOLDER_OPEN, CMD_OPEN, false, false, false};
    if (files != 0u) {
        if (all == 1u)
            items[n++] = (wm_menu_item_t){TR("ファイルの場所を開く"), WM_ICON_FOLDER, CMD_SHOW_IN_FILES, false, false, false};
        items[n++] = (wm_menu_item_t){TR("切り取り"), WM_ICON_CUT, CMD_CUT, false, false, true};
        items[n++] = (wm_menu_item_t){TR("コピー"), WM_ICON_COPY, CMD_COPY, false, false, false};
        items[n++] = (wm_menu_item_t){TR("名前の変更"), WM_ICON_RENAME, CMD_RENAME, all != 1u, false, true};
        items[n++] = (wm_menu_item_t){TR("ごみ箱に入れる"), WM_ICON_TRASH, CMD_TRASH, false, false, false};
    }
    if (files < all)
        items[n++] = (wm_menu_item_t){TR("デスクトップから外す"), WM_ICON_CLOSE, CMD_TAKE_OFF, false, false, true};
    wm_menu_open(state, x, y, items, n, run_command, 0u);
}

void wm_desktop_open_menu(wm_state_t *state, int32_t x, int32_t y)
{
    stop_edit(state, true);
    const int32_t index = item_at(state, x, y);
    if (index < 0) {
        select_only(state, -1);
        open_background_menu(state, x, y);
        return;
    }
    if (!wm_desktop_items_at((uint32_t)index)->selected) select_only(state, index);
    g.focus = index;
    open_item_menu(state, x, y);
}

void wm_desktop_toggle_app(wm_state_t *state, const wm_launcher_app_t *app)
{
    load_once(state);
    if (wm_desktop_has_app(app)) wm_desktop_remove_app(state, app->path, app->argument);
    else wm_desktop_add_app(state, app);
    forget_items();
    damage(state, screen_rect(state));
}

void wm_desktop_hover(wm_state_t *state, int32_t x, int32_t y, bool reachable)
{
    const int32_t index = reachable ? item_at(state, x, y) : -1;
    if (index == g.hover) return;
    damage_item(state, g.hover);
    g.hover = index;
    damage_item(state, g.hover);
}

void wm_desktop_press(wm_state_t *state, int32_t x, int32_t y, uint64_t now_ms)
{
    const int32_t index = item_at(state, x, y);
    if (g_edit.active && index != g_edit.item) {
        stop_edit(state, true);
        return;
    }
    if (g_edit.active) return;
    const bool add = (state->input.modifiers & INPUT_KBD_MOD_CTRL) != 0u;
    const bool again = index >= 0 && index == g.clicked && now_ms - g.clicked_ms <= DOUBLE_CLICK_MS;
    g.start_x = g.x = x;
    g.start_y = g.y = y;
    g.deselect = false;
    g.clicked = again ? -1 : index;
    g.clicked_ms = now_ms;
    if (index < 0) {
        if (!add) select_only(state, -1);
        g.grab = GRAB_BAND;
        return;
    }
    if (again && !add) {
        select_only(state, index);
        open_selected(state);
        return;
    }
    const bool selected = wm_desktop_items_at((uint32_t)index)->selected;
    if (add) select_item(state, index, !selected);
    else if (!selected) select_only(state, index);
    else g.deselect = true;
    g.focus = index;
    g.grab = GRAB_ITEM;
}

bool wm_desktop_grabbed(void)
{
    return g.grab != GRAB_NONE;
}

static void damage_dragged(wm_state_t *state)
{
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        if (!item->selected || item->column < 0) continue;
        damage(state, moved(item_rect(item), g.x - g.start_x, g.y - g.start_y));
        damage(state, item_rect(item));
    }
}

static int32_t drop_target(const wm_state_t *state, int32_t x, int32_t y)
{
    const int32_t index = item_at(state, x, y);
    if (index < 0) return -1;
    const wm_desktop_item_t *item = wm_desktop_items_at((uint32_t)index);
    return !item->selected && (item->kind == WM_DESKTOP_TRASH || item->kind == WM_DESKTOP_FOLDER)
               ? index : -1;
}

static void select_in_band(wm_state_t *state)
{
    const wm_rect_t band = band_rect();
    const bool add = (state->input.modifiers & INPUT_KBD_MOD_CTRL) != 0u;
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        const wm_rect_t cell = item_rect(item);
        if (cell.w == 0u) continue;
        const wm_rect_t core = {cell.x + WM_PX(16), cell.y + ICON_TOP, cell.w - WM_PX(32u),
                                (uint32_t)(LABEL_TOP + LABEL_LINE - ICON_TOP)};
        const bool hit = wm_rect_intersects(core, band);
        if (hit || !add) select_item(state, (int32_t)i, hit);
    }
}

void wm_desktop_drag(wm_state_t *state, int32_t x, int32_t y)
{
    if (x == g.x && y == g.y) return;
    if (g.grab == GRAB_ITEM) {
        const int32_t dx = x - g.start_x, dy = y - g.start_y;
        if (dx * dx + dy * dy < DRAG_START * DRAG_START) return;
        select_item(state, g.focus, true);
        g.grab = GRAB_MOVE;
        g.clicked = -1;
    }
    if (g.grab == GRAB_BAND) damage(state, band_rect());
    else damage_dragged(state);
    g.x = x;
    g.y = y;
    if (g.grab == GRAB_BAND) {
        select_in_band(state);
        damage(state, band_rect());
        return;
    }
    damage_dragged(state);
    const int32_t target = drop_target(state, x, y);
    if (target == g.target) return;
    damage_item(state, g.target);
    g.target = target;
    damage_item(state, g.target);
}

static int32_t cells_moved(int32_t distance, int32_t cell)
{
    return (distance >= 0 ? distance + cell / 2 : distance - cell / 2) / cell;
}

static void drop(wm_state_t *state)
{
    const wm_desktop_item_t *onto = g.target < 0 ? NULL : wm_desktop_items_at((uint32_t)g.target);
    if (onto && onto->kind == WM_DESKTOP_TRASH) {
        for_selected_files(state, trash_one);
    } else if (onto) {
        g_move_into = onto->path;
        for_selected_files(state, move_one);
    } else {
        const int32_t columns = cells_moved(g.x - g.start_x, CELL_W);
        const int32_t rows = cells_moved(g.y - g.start_y, CELL_H);
        if (columns != 0 || rows != 0) wm_desktop_items_move_selected(columns, rows);
    }
}

void wm_desktop_release(wm_state_t *state, int32_t x, int32_t y, bool reachable)
{
    if (g.grab == GRAB_NONE) return;
    wm_desktop_drag(state, x, y);
    const grab_t grab = g.grab;
    if (grab == GRAB_BAND) damage(state, band_rect());
    if (grab == GRAB_MOVE) {
        damage_dragged(state);
        if (reachable) drop(state);
        damage(state, screen_rect(state));
    }
    if (grab == GRAB_ITEM && g.deselect) select_only(state, g.focus);
    g.grab = GRAB_NONE;
    g.target = -1;
}

void wm_desktop_leave(wm_state_t *state)
{
    stop_edit(state, true);
    select_all(state, false);
    g.grab = GRAB_NONE;
}

bool wm_desktop_editing(void)
{
    return g_edit.active;
}

static void erase(uint32_t from, uint32_t to)
{
    memmove(g_edit.text + from, g_edit.text + to, g_edit.length - to + 1u);
    g_edit.length -= to - from;
    g_edit.caret = from;
}

static uint32_t before_caret(void)
{
    uint32_t at = g_edit.caret;
    while (at != 0u && ((uint8_t)g_edit.text[--at] & 0xC0u) == 0x80u) {}
    return at;
}

static uint32_t after_caret(void)
{
    const char *next = g_edit.text + g_edit.caret;
    (void)text_next_codepoint(&next);
    return (uint32_t)(next - g_edit.text);
}

void wm_desktop_insert_text(wm_state_t *state, const char *text)
{
    if (!g_edit.active) return;
    erase(g_edit.marked != 0u ? 0u : g_edit.caret,
          g_edit.marked != 0u ? g_edit.marked : g_edit.caret);
    g_edit.marked = 0u;
    const uint32_t length = (uint32_t)strlen(text);
    if (g_edit.length + length < sizeof(g_edit.text)) {
        memmove(g_edit.text + g_edit.caret + length, g_edit.text + g_edit.caret,
                g_edit.length - g_edit.caret + 1u);
        memcpy(g_edit.text + g_edit.caret, text, length);
        g_edit.length += length;
        g_edit.caret += length;
    }
    damage_item(state, g_edit.item);
}

static void edit_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    const bool ctrl = (event->modifiers & INPUT_KBD_MOD_CTRL) != 0u;
    const uint32_t marked = g_edit.marked;
    switch (event->keycode) {
    case KEY_ENTER:
    case KEY_KPENTER:   stop_edit(state, true); return;
    case KEY_ESC:       stop_edit(state, false); return;
    case KEY_BACKSPACE: erase(marked ? 0u : before_caret(), marked ? marked : g_edit.caret); break;
    case KEY_DELETE:    erase(marked ? 0u : g_edit.caret, marked ? marked : after_caret()); break;
    case KEY_LEFT:      g_edit.caret = marked ? 0u : before_caret(); break;
    case KEY_RIGHT:     g_edit.caret = marked ? marked : after_caret(); break;
    case KEY_HOME:      g_edit.caret = 0u; break;
    case KEY_END:       g_edit.caret = g_edit.length; break;
    default:
        if (ctrl && event->keycode == KEY_A) {
            g_edit.marked = g_edit.caret = g_edit.length;
            damage_item(state, g_edit.item);
        } else if (!ctrl && event->ascii >= 32u && event->ascii < 127u) {
            const char typed[2] = {(char)event->ascii, '\0'};
            wm_desktop_insert_text(state, typed);
        }
        return;
    }
    g_edit.marked = 0u;
    damage_item(state, g_edit.item);
}

static void step(wm_state_t *state, int32_t columns, int32_t rows)
{
    const wm_desktop_item_t *from = g.focus < 0 ? NULL : wm_desktop_items_at((uint32_t)g.focus);
    int32_t best = -1, best_cost = INT32_MAX;
    for (uint32_t i = 0u; i < wm_desktop_items_count(); ++i) {
        const wm_desktop_item_t *item = wm_desktop_items_at(i);
        if (item->column < 0 || (int32_t)i == g.focus) continue;
        int32_t cost;
        if (!from) {
            cost = item->column * 64 + item->row;
        } else {
            const int32_t dx = item->column - from->column, dy = item->row - from->row;
            const int32_t along = dx * columns + dy * rows;
            const int32_t across = columns != 0 ? dy : dx;
            if (along <= 0) continue;
            cost = along + (across < 0 ? -across : across) * 8;
        }
        if (cost >= best_cost) continue;
        best = (int32_t)i;
        best_cost = cost;
    }
    if (best >= 0) select_only(state, best);
}

static void menu_from_keyboard(wm_state_t *state)
{
    const wm_desktop_item_t *item = g.focus < 0 ? NULL : wm_desktop_items_at((uint32_t)g.focus);
    if (item && item->selected && item->column >= 0) {
        const wm_rect_t cell = item_rect(item);
        wm_desktop_open_menu(state, cell.x + CELL_W / 2, cell.y + CELL_H / 2);
    } else {
        open_background_menu(state, (int32_t)state->scene.cursor_x, (int32_t)state->scene.cursor_y);
    }
}

static bool find_by_letter(wm_state_t *state, char letter)
{
    const uint32_t count = wm_desktop_items_count();
    const char wanted[2] = {letter, '\0'};
    for (uint32_t i = 1u; i <= count; ++i) {
        const uint32_t index = (uint32_t)(g.focus + (int32_t)i) % count;
        const wm_desktop_item_t *item = wm_desktop_items_at(index);
        if (item->column < 0 ||
            strncasecmp(wm_desktop_item_label(state, item), wanted, 1u) != 0) continue;
        select_only(state, (int32_t)index);
        return true;
    }
    return false;
}

static bool shortcut(wm_state_t *state, uint16_t key)
{
    switch (key) {
    case KEY_A: select_all(state, true); return true;
    case KEY_C: clipboard_put(false); return true;
    case KEY_X: clipboard_put(true); return true;
    case KEY_V: paste(state); return true;
    default:    return false;
    }
}

bool wm_desktop_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    load_once(state);
    if (!event->pressed) return g_edit.active;
    if (g_edit.active) {
        edit_key(state, event);
        return true;
    }
    if ((event->modifiers & INPUT_KBD_MOD_ALT) != 0u) return false;
    if ((event->modifiers & INPUT_KBD_MOD_CTRL) != 0u) return shortcut(state, event->keycode);
    switch (event->keycode) {
    case KEY_UP:      step(state, 0, -1); return true;
    case KEY_DOWN:    step(state, 0, 1); return true;
    case KEY_LEFT:    step(state, -1, 0); return true;
    case KEY_RIGHT:   step(state, 1, 0); return true;
    case KEY_ENTER:
    case KEY_KPENTER: open_selected(state); return true;
    case KEY_F2:      start_edit(state, g.focus); return true;
    case KEY_F5:      reload(state); return true;
    case KEY_DELETE:  for_selected_files(state, trash_one); return true;
    case KEY_ESC:     select_only(state, -1); return true;
    case KEY_COMPOSE: menu_from_keyboard(state); return true;
    default:          break;
    }
    return event->ascii > 32u && event->ascii < 127u && find_by_letter(state, (char)event->ascii);
}
