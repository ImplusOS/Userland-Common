#include "../../../../Userland/API/Source/Language.h"
#include "WM_Screenshot.h"

#include "../Compositor/WM_Compositor.h"
#include "../Compositor/WM_Damage.h"
#include "../Compositor/WM_Raster.h"
#include "../SceneGraph/WM_Node.h"
#include "../UI/WM_Notification.h"
#include "../../../API/Source/Clipboard.h"
#include "../../../API/Source/File.h"
#include "../../../API/Source/Png.h"
#include "../../../API/Source/Session.h"
#include "../../../API/Source/TimeZone.h"
#include "../../../../Kernel/Source/Include/Kernel/KeyCodes.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define ROWS_PER_STEP   24u
#define SAME_NAME_MAX   100u
#define AREA_MIN        4u
#define TITLE_TEXT      "スクリーンショット"

static struct {
    uint32_t *pixels;
    uint32_t width, height;
    wm_rect_t area;
    bool selecting;
    bool dragging;
    int32_t from_x, from_y;
    png_writer_t *writer;
    uint32_t row;
    session_t session;
    char path[SESSION_PATH_MAX + 64u];
} g;

static void release_picture(void)
{
    free(g.pixels);
    free(g.writer);
    g.pixels = NULL;
    g.writer = NULL;
    g.selecting = false;
    g.dragging = false;
}

static bool choose_path(const wm_state_t *state)
{
    char dir[SESSION_PATH_MAX];
    struct timespec now;
    struct tm local;
    memset(&g.session, 0, sizeof(g.session));
    if (!session_get(&g.session) || !session_user_dir("Pictures", dir, sizeof(dir)) ||
        !session_make_dirs(dir) || clock_gettime(CLOCK_REALTIME, &now) != 0 ||
        !timezone_local(settings_timezone_rule(&state->settings), now.tv_sec, &local)) {
        return false;
    }
    for (uint32_t i = 1u; i < SAME_NAME_MAX; ++i) {
        char again[16] = "";
        if (i > 1u) snprintf(again, sizeof(again), " (%u)", (unsigned)i);
        const int n = snprintf(g.path, sizeof(g.path),
                               "%s/Screenshot %04d-%02d-%02d %02d-%02d-%02d%s.png", dir,
                               local.tm_year + 1900, local.tm_mon + 1, local.tm_mday,
                               local.tm_hour, local.tm_min, local.tm_sec, again);
        if (n <= 0 || (size_t)n >= sizeof(g.path)) return false;
        file_stat_t st;
        memset(&st, 0, sizeof(st));
        if (file_stat(g.path, &st) < 0 || !st.exists) return true;
    }
    return false;
}

static void start_saving(wm_state_t *state)
{
    g.selecting = false;
    g.dragging = false;
    g.row = 0u;
    g.writer = malloc(sizeof(*g.writer));
    if (g.writer == NULL || !choose_path(state) ||
        !png_begin(g.writer, g.path, g.area.w, g.area.h)) {
        release_picture();
        wm_notification_add(state, TITLE_TEXT, TR("保存できませんでした"));
    }
}

void wm_screenshot_take(wm_state_t *state, wm_shot_kind_t kind)
{
    if (g.pixels != NULL) return;
    g.width = state->compositor.framebuffer_width;
    g.height = state->compositor.framebuffer_height;
    const wm_rect_t screen = {0, 0, g.width, g.height};
    g.area = screen;
    if (kind == WM_SHOT_WINDOW) {
        const wm_window_t *w = wm_scene_find(&state->scene, state->scene.focused_id);
        if (w == NULL || !wm_window_on_screen(w)) return;
        wm_rect_t frame = w->frame;
        frame.h += w->is_system ? 0u : state->theme.title_height;
        g.area = wm_rect_intersection(frame, screen);
        if (g.area.w == 0u || g.area.h == 0u) return;
    }
    g.pixels = malloc((size_t)g.width * g.height * sizeof(uint32_t));
    if (g.pixels == NULL) {
        wm_notification_add(state, TITLE_TEXT, TR("メモリが足りません"));
        return;
    }
    wm_compositor_capture(state, g.pixels);
    if (kind == WM_SHOT_AREA) {
        g.selecting = true;
        g.dragging = false;
        g.area = (wm_rect_t){0, 0, 0u, 0u};
        wm_compositor_damage_all(state);
    } else {
        start_saving(state);
    }
}

bool wm_screenshot_selecting(void)
{
    return g.selecting;
}

void wm_screenshot_cancel(wm_state_t *state)
{
    if (!g.selecting) return;
    release_picture();
    wm_compositor_damage_all(state);
}

bool wm_screenshot_key(wm_state_t *state, const input_keyboard_event_t *event)
{
    if (g.selecting) {
        if (event->pressed && event->keycode == KEY_ESC) wm_screenshot_cancel(state);
        return true;
    }
    if (event->keycode != KEY_SYSRQ) return false;
    if (event->pressed) {
        wm_screenshot_take(state, (event->modifiers & INPUT_KBD_MOD_ALT) != 0u ? WM_SHOT_WINDOW
                                                                               : WM_SHOT_SCREEN);
    }
    return true;
}

static void damage_area(wm_state_t *state, wm_rect_t area)
{
    const wm_rect_t wide = {area.x - 2, area.y - 2, area.w + 4u, area.h + 4u};
    wm_region_add(&state->compositor.damage, wide, (wm_rect_t){0, 0, g.width, g.height});
}

void wm_screenshot_pointer(wm_state_t *state, int32_t x, int32_t y, bool down, bool up)
{
    if (!g.selecting) return;
    if (g.width != state->compositor.framebuffer_width ||
        g.height != state->compositor.framebuffer_height) {
        wm_screenshot_cancel(state);
        return;
    }
    if (down) {
        g.dragging = true;
        g.from_x = x;
        g.from_y = y;
    }
    if (!g.dragging) return;
    const int32_t left = wm_min_i32(g.from_x, x);
    const int32_t top = wm_min_i32(g.from_y, y);
    const wm_rect_t next = {left, top, (uint32_t)(wm_max_i32(g.from_x, x) - left) + 1u,
                            (uint32_t)(wm_max_i32(g.from_y, y) - top) + 1u};
    if (memcmp(&next, &g.area, sizeof(next)) != 0) {
        damage_area(state, g.area);
        damage_area(state, next);
        g.area = next;
    }
    if (!up) return;
    g.dragging = false;
    if (g.area.w < AREA_MIN || g.area.h < AREA_MIN) {
        g.area = (wm_rect_t){0, 0, 0u, 0u};
        return;
    }
    start_saving(state);
    wm_compositor_damage_all(state);
}

void wm_screenshot_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    const wm_rect_t clip = canvas->clip;
    for (uint32_t row = 0u; row < clip.h; ++row) {
        const uint32_t y = (uint32_t)clip.y + row;
        if (y >= g.height) break;
        const bool in_rows = y >= (uint32_t)g.area.y && y < (uint32_t)g.area.y + g.area.h;
        const uint32_t *from = &g.pixels[(size_t)y * g.width];
        uint32_t *to = &canvas->pixels[(size_t)y * canvas->stride];
        for (uint32_t x = (uint32_t)clip.x; x < (uint32_t)clip.x + clip.w && x < g.width; ++x) {
            const bool inside = in_rows && x >= (uint32_t)g.area.x &&
                                x < (uint32_t)g.area.x + g.area.w;
            to[x] = 0xFF000000u | (inside ? from[x] : (from[x] >> 1) & 0x007F7F7Fu);
        }
    }
    if (g.area.w != 0u) {
        const wm_rect_t edge = {g.area.x - 1, g.area.y - 1, g.area.w + 2u, g.area.h + 2u};
        wm_canvas_stroke_rounded(canvas, edge, 0u, 1u, state->theme.color.accent);
    }
}

static void copy_to_clipboard(const char *path)
{
    file_stat_t st;
    memset(&st, 0, sizeof(st));
    if (file_stat(path, &st) < 0 || st.size == 0u || st.size > CLIPBOARD_MAX) return;
    uint8_t *png = malloc((size_t)st.size);
    const int32_t fd = png != NULL ? file_open(path, 0u) : -1;
    size_t got = 0u;
    while (fd >= 0 && got < st.size) {
        const int64_t n = file_read(fd, png + got, (size_t)st.size - got);
        if (n <= 0) break;
        got += (size_t)n;
    }
    if (fd >= 0) (void)file_close(fd);
    if (got == st.size) {
        const clipboard_content_t content = {.png = png, .png_length = got};
        (void)clipboard_set(&content);
    }
    free(png);
}

bool wm_screenshot_poll(wm_state_t *state)
{
    if (g.writer == NULL) return false;
    bool good = true;
    for (uint32_t i = 0u; i < ROWS_PER_STEP && g.row < g.area.h && good; ++i, ++g.row) {
        const size_t y = (size_t)((uint32_t)g.area.y + g.row);
        good = png_add_row(g.writer, &g.pixels[y * g.width + (uint32_t)g.area.x]);
    }
    if (good && g.row < g.area.h) return true;
    good = png_finish(g.writer) && good;
    if (good) {
        copy_to_clipboard(g.path);
        wm_notification_add(state, TITLE_TEXT, TR("ピクチャに保存しました"));
    } else {
        (void)file_unlink(g.path);
        wm_notification_add(state, TITLE_TEXT, TR("保存できませんでした"));
    }
    release_picture();
    return true;
}
