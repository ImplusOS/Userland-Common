#include "../../../../Userland/API/Source/Language.h"
#include "WM_Desktop.h"
#include "WM_Icons.h"
#include "WM_Taskbar.h"

#include "../Compositor/WM_Raster.h"
#include "../Core/WM_Assets.h"
#include "../Font/WM_Font.h"
#include "../../../../Userland/API/Source/File.h"

#include <stdio.h>
#include <string.h>

#define ICON_CFG          "/var/System/desktop.icons"
#define ICON_CFG_DEFAULT  "/Userland/com.ImplusOS.windowmanager/Resource/Apps/desktop.icons"

#define CELL_W        WM_PX(88)
#define CELL_H        WM_PX(90)
#define MARGIN_X      WM_PX(20)
#define MARGIN_Y      WM_PX(20)
#define ICON_BOX      WM_PX(36)
#define LABEL_SHADOW 0x59000000u
#define LABEL_H       WM_PX(16)

typedef struct {
    char label[48];
    char path[192];

    char argument[WM_APP_ARG_MAX];
} desktop_icon_t;

static desktop_icon_t g_icons[WM_DESKTOP_MAX_ICONS];
static uint32_t        g_icon_count;
static int             g_loaded;

static bool            g_shipped_set;

static wm_icon_kind_t kind_for(const char *label, const char *path,
                               const char *argument)
{
    (void)label;
    if (strstr(path, "terminal") || strstr(argument, "xterm"))
        return WM_ICON_TERMINAL;
    if (strstr(path, "linuxapp") || strstr(path, "gtk3demo"))
        return WM_ICON_APPS;
    return WM_ICON_DOC;
}

static bool parse_line(char *line, desktop_icon_t *out)
{
    memset(out, 0, sizeof(*out));
    char *fields[3] = {line, NULL, NULL};
    uint32_t count = 1u;
    char *cursor = line;
    while (count < 3u) {
        char *separator = strchr(cursor, '|');
        if (!separator) break;
        *separator = '\0';
        cursor = separator + 1;
        fields[count++] = cursor;
    }
    const char *label = count >= 2u ? fields[0] : "";
    const char *path  = count >= 2u ? fields[1] : fields[0];
    const char *argument = count >= 3u ? fields[2] : "";
    strncpy(out->label, label, sizeof(out->label) - 1u);
    strncpy(out->path, path, sizeof(out->path) - 1u);
    strncpy(out->argument, argument, sizeof(out->argument) - 1u);
    for (char *p = out->path; *p; ++p) if (*p == '\r') { *p = '\0'; break; }
    for (char *p = out->argument; *p; ++p) if (*p == '\r') { *p = '\0'; break; }
    return out->path[0] != '\0';
}

static bool load_from(const char *config_path)
{
    file_stat_t st;
    if (file_stat(config_path, &st) < 0 || !st.exists || st.is_dir ||
        st.size == 0 || st.size > 8192u)
        return false;
    int32_t fd = file_open(config_path, 0);
    if (fd < 0) return false;
    char buf[8193];
    int64_t n = file_read(fd, buf, sizeof(buf) - 1);
    file_close(fd);
    if (n <= 0) return false;
    buf[n] = '\0';

    char *line = buf;
    while (*line && g_icon_count < WM_DESKTOP_MAX_ICONS) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        while (*line == ' ' || *line == '\t') ++line;
        if (line[0] && line[0] != '#') {
            desktop_icon_t icon;
            if (parse_line(line, &icon)) g_icons[g_icon_count++] = icon;
        }
        if (!nl) break;
        line = nl + 1;
    }
    return g_icon_count != 0u;
}

void wm_desktop_reload(void)
{
    g_loaded = 1;
    g_icon_count = 0;
    g_shipped_set = false;
    if (load_from(ICON_CFG)) return;
    g_shipped_set = true;
    (void)load_from(ICON_CFG_DEFAULT);
}

static int32_t icon_app(const wm_state_t *state, uint32_t i, bool *shown)
{
    int32_t app = wm_assets_find_app(&state->assets, g_icons[i].path,
                                     g_icons[i].argument);
    *shown = !g_shipped_set || g_icons[i].label[0] != '\0' || app >= 0;
    return app;
}

static uint32_t rows_per_column(const wm_state_t *state)
{
    wm_rect_t dock = wm_taskbar_rect(state);
    int32_t top = MARGIN_Y;
    int32_t bottom = (int32_t)state->compositor.framebuffer_height - MARGIN_Y;
#if WM_TASKBAR_AT_TOP
    top = dock.y + (int32_t)dock.h + MARGIN_Y;
#else
    if (dock.h != 0u && dock.y < bottom) bottom = dock.y - WM_PX(8);
#endif
    int32_t usable = bottom - top;
    if (usable < CELL_H) return 1u;
    return (uint32_t)(usable / CELL_H);
}

static int32_t grid_top(const wm_state_t *state)
{
#if WM_TASKBAR_AT_TOP
    wm_rect_t dock = wm_taskbar_rect(state);
    return dock.y + (int32_t)dock.h + MARGIN_Y;
#else
    (void)state;
    return MARGIN_Y;
#endif
}

static void icon_cell(const wm_state_t *state, uint32_t index,
                      wm_rect_t *box, wm_rect_t *label)
{
    uint32_t rows = rows_per_column(state);
    uint32_t column = index / rows;
    uint32_t row = index % rows;
    int32_t cell_x = MARGIN_X + (int32_t)column * CELL_W;
    int32_t cell_y = grid_top(state) + (int32_t)row * CELL_H;
    box->x = cell_x + (CELL_W - ICON_BOX) / 2;
    box->y = cell_y;
    box->w = (uint32_t)ICON_BOX;
    box->h = (uint32_t)ICON_BOX;
    label->x = cell_x;
    label->y = cell_y + ICON_BOX + WM_PX(4);
    label->w = (uint32_t)CELL_W;
    label->h = (uint32_t)LABEL_H;
}

static void draw_label(wm_font_t *font, wm_canvas_t *canvas, int32_t x,
                       int32_t y, const char *text, uint32_t color, float size,
                       uint32_t width)
{
    static const struct { int8_t x, y; } shadow[] = {
        {-1, 0}, {1, 0}, {0, -1}, {0, 1}, {-1, 2}, {1, 2}, {0, 2},
    };
    for (uint32_t i = 0; i < sizeof(shadow) / sizeof(shadow[0]); ++i)
        wm_font_draw(font, canvas, x + shadow[i].x, y + shadow[i].y, text,
                     LABEL_SHADOW, size, width);
    wm_font_draw(font, canvas, x, y, text, color, size, width);
}

void wm_desktop_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state || !canvas) return;
    if (!g_loaded) wm_desktop_reload();

    uint32_t cell = 0u;
    for (uint32_t i = 0; i < g_icon_count; ++i) {
        bool shown;
        int32_t app_index = icon_app(state, i, &shown);
        if (!shown) continue;
        wm_rect_t box, label;
        icon_cell(state, cell++, &box, &label);
        if (box.x + (int32_t)box.w > (int32_t)state->compositor.framebuffer_width)
            break;

        const wm_launcher_app_t *app = app_index >= 0
            ? &state->assets.apps[(uint32_t)app_index] : NULL;

        const theme_t *th = &state->theme.color;
        uint32_t on_wallpaper = th->dark ? th->text
                                                      : th->surface;
        if (app && app->icon_pixels) {
            wm_canvas_blit_scaled(canvas, box, app->icon_pixels,
                                  app->icon_width, app->icon_height, 255u,
                                  THEME_RADIUS);
        } else if (app && app->vector_icon >= 0) {
            wm_icon_draw(canvas, box, (wm_icon_kind_t)app->vector_icon,
                         on_wallpaper);
        } else {
            wm_icon_draw(canvas, box,
                         kind_for(g_icons[i].label, g_icons[i].path,
                                  g_icons[i].argument),
                         on_wallpaper);
        }

        const char *txt = g_icons[i].label[0] ? TR(g_icons[i].label)
                        : app                 ? TR(app->name)
                                              : g_icons[i].path;
        float size = THEME_FONT_SMALL;
        uint32_t tw = wm_font_measure(&state->font, txt, size);
        int32_t tx = label.x + ((int32_t)label.w - (int32_t)tw) / 2;
        if (tx < label.x) tx = label.x;
        draw_label(&state->font, canvas, tx, label.y, txt, on_wallpaper,
                   size, label.w);
    }
}

const char *wm_desktop_hit_test(const wm_state_t *state, int32_t x, int32_t y,
                                const char **argument_out)
{
    if (argument_out) *argument_out = NULL;
    if (!state) return NULL;
    if (!g_loaded) wm_desktop_reload();
    uint32_t cell = 0u;
    for (uint32_t i = 0; i < g_icon_count; ++i) {
        bool shown;
        (void)icon_app(state, i, &shown);
        if (!shown) continue;
        wm_rect_t box, label;
        icon_cell(state, cell++, &box, &label);
        if (x >= box.x - WM_PX(8) && x < box.x + (int32_t)box.w + WM_PX(8) &&
            y >= box.y - WM_PX(4) && y < label.y + (int32_t)label.h) {
            if (!g_icons[i].path[0]) return NULL;
            if (argument_out && g_icons[i].argument[0])
                *argument_out = g_icons[i].argument;
            return g_icons[i].path;
        }
    }
    return NULL;
}
