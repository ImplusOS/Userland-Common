#include "WM_Compositor.h"

#include "WM_Damage.h"
#include "WM_Gpu.h"
#include "WM_Raster.h"
#include "WM_Spatial.h"
#include "../Decoration/WM_Decoration.h"
#include "../SceneGraph/WM_Node.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_StartMenu.h"
#include "../UI/WM_Taskbar.h"
#include "../UI/WM_Icons.h"
#include "../UI/WM_Desktop.h"
#include "../UI/WM_Menu.h"
#include "../UI/WM_WifiPanel.h"
#include "../IME/WM_Ime.h"
#include "../Lock/WM_Lock.h"
#include "../Input/WM_StickyKeys.h"
#include "../Shot/WM_Screenshot.h"
#include "../UI/WM_TrayPanel.h"
#include "../../../../Userland/Source/Syscalls.h"
#include "../../../../Userland/API/Source/Process.h"

#include <stdlib.h>
#include <string.h>

#define WM_CURSOR_FILL 0xFFFFFFFFu

static wm_rect_t display_bounds(const wm_state_t *state)
{
    return (wm_rect_t){0, 0, state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height};
}

static uint32_t display_stride_or_width(uint32_t width)
{
    display_mode_info_t mode;
    memset(&mode, 0, sizeof(mode));
    if (display_get_monitor_mode_info(0u, 0u, &mode) >= 0 &&
        mode.stride >= width) {
        return mode.stride;
    }
    return width;
}

static void flush_rect(wm_state_t *state, wm_rect_t rect);

bool wm_compositor_init(wm_state_t *state, uint32_t width, uint32_t height)
{
    if (!state || !width || !height) return false;
    uint64_t bytes64 = (uint64_t)width * height * sizeof(uint32_t);
    if (bytes64 > SIZE_MAX || bytes64 > UINT32_MAX) return false;
    wm_compositor_t *c = &state->compositor;
    memset(c, 0, sizeof(*c));
    c->shadow     = (uint32_t *)malloc((size_t)bytes64);
    c->background = (uint32_t *)malloc((size_t)bytes64);
    if (!c->shadow || !c->background) { wm_compositor_destroy(c); return false; }
    c->framebuffer_width  = width;
    c->framebuffer_height = height;
    c->framebuffer_stride = display_stride_or_width(width);
    c->mapped_framebuffer = (uint32_t *)sys_get_display_framebuffer();
    c->buffer_bytes       = (uint32_t)bytes64;
    wm_region_reset(&c->damage);

    (void)wm_gpu_init(state);
    return true;
}

bool wm_compositor_resize(wm_state_t *state, uint32_t width, uint32_t height)
{
    if (!state || !width || !height) return false;
    wm_compositor_t *c = &state->compositor;
    if (c->framebuffer_width == width &&
        c->framebuffer_height == height &&
        c->shadow && c->background) {
        return true;
    }

    uint64_t bytes64 = (uint64_t)width * height * sizeof(uint32_t);
    if (bytes64 > SIZE_MAX || bytes64 > UINT32_MAX) return false;

    uint32_t *shadow = (uint32_t *)malloc((size_t)bytes64);
    uint32_t *background = (uint32_t *)malloc((size_t)bytes64);
    if (!shadow || !background) {
        free(shadow);
        free(background);
        return false;
    }

    free(c->shadow);
    free(c->background);
    c->shadow = shadow;
    c->background = background;
    c->framebuffer_width = width;
    c->framebuffer_height = height;
    c->framebuffer_stride = display_stride_or_width(width);
    c->mapped_framebuffer = (uint32_t *)sys_get_display_framebuffer();
    c->buffer_bytes = (uint32_t)bytes64;
    c->previous_cursor_x = 0u;
    c->previous_cursor_y = 0u;
    c->previous_cursor_visible = false;
    c->previous_cursor_style = WM_CURSOR_DEFAULT;
    wm_region_reset(&c->damage);
    wm_gpu_resize(state);
    return true;
}

void wm_compositor_leave_screen(wm_state_t *state)
{
    wm_gpu_leave_screen();
    state->compositor.mapped_framebuffer = NULL;
    display_release_framebuffer();
}

void wm_compositor_take_screen(wm_state_t *state)
{
    wm_compositor_t *c = &state->compositor;
    c->framebuffer_stride = display_stride_or_width(c->framebuffer_width);
    c->mapped_framebuffer = (uint32_t *)sys_get_display_framebuffer();
}

void wm_compositor_destroy(wm_compositor_t *compositor)
{
    if (!compositor) return;
    wm_gpu_shutdown();
    free(compositor->shadow);
    free(compositor->background);
    compositor->mapped_framebuffer = NULL;
    memset(compositor, 0, sizeof(*compositor));
}

void wm_compositor_draw_wallpaper(wm_state_t *state, wm_canvas_t *canvas)
{
    wm_rect_t flat;
    const uint32_t img_w = state->assets.wallpaper_width;
    const uint32_t img_h = state->assets.wallpaper_height;
    if (!state->assets.wallpaper_pixels || img_w == 0u || img_h == 0u) return;
    if (!wm_spatial_flat_rect(state, &flat)) {
        const uint32_t fb_w = state->compositor.framebuffer_width;
        const uint32_t fb_h = state->compositor.framebuffer_height;
        if ((uint64_t)fb_w * img_h >= (uint64_t)fb_h * img_w) {
            flat.w = fb_w;
            flat.h = (uint32_t)(((uint64_t)img_h * fb_w + img_w / 2u) / img_w);
        } else {
            flat.h = fb_h;
            flat.w = (uint32_t)(((uint64_t)img_w * fb_h + img_h / 2u) / img_h);
        }
        flat.x = (int32_t)(((int64_t)fb_w - (int64_t)flat.w) / 2);
        flat.y = (int32_t)(((int64_t)fb_h - (int64_t)flat.h) / 2);
    }
    wm_canvas_blit_scaled(canvas, flat, state->assets.wallpaper_pixels,
                          img_w, img_h, 255u, 0u);
}

void wm_compositor_generate_background(wm_state_t *state)
{
    if (!state || !state->compositor.background) return;
    wm_gpu_background_changed();
    wm_canvas_t canvas;
    wm_canvas_init(&canvas, state->compositor.background,
                   state->compositor.framebuffer_width,
                   state->compositor.framebuffer_height,
                   state->compositor.framebuffer_width);
    wm_canvas_fill(&canvas, display_bounds(state), state->theme.color.bg);
    if (wm_spatial_ready(state)) wm_spatial_draw(state, &canvas);
    else wm_compositor_draw_wallpaper(state, &canvas);
}

void wm_compositor_damage_all(wm_state_t *state)
{
    if (state) wm_region_add_full(&state->compositor.damage);
}

bool wm_compositor_has_pending_frame(const wm_state_t *state)
{
    if (!state) return false;
    const wm_compositor_t *c = &state->compositor;
    if (!wm_region_is_empty(&c->damage)) return true;
    if (wm_spatial_needs_frame()) return true;
    return c->previous_cursor_visible != state->scene.cursor_visible ||
           c->previous_cursor_x       != state->scene.cursor_x       ||
           c->previous_cursor_y       != state->scene.cursor_y       ||
           c->previous_cursor_style   != state->scene.cursor_style;
}

bool wm_compositor_pending_is_cursor_only(const wm_state_t *state)
{
    if (!state) return false;
    const wm_compositor_t *c = &state->compositor;

    if (!wm_region_is_empty(&c->damage)) return false;
    if (wm_spatial_needs_frame()) return false;
    return c->previous_cursor_visible != state->scene.cursor_visible ||
           c->previous_cursor_x       != state->scene.cursor_x       ||
           c->previous_cursor_y       != state->scene.cursor_y       ||
           c->previous_cursor_style   != state->scene.cursor_style;
}

static void copy_background(wm_state_t *state, wm_rect_t rect)
{
    uint32_t width = state->compositor.framebuffer_width;
    for (uint32_t row = 0; row < rect.h; ++row) {
        uint32_t offset = (uint32_t)(rect.y+(int32_t)row)*width+(uint32_t)rect.x;
        memcpy(&state->compositor.shadow[offset],
               &state->compositor.background[offset],
               (size_t)rect.w * sizeof(uint32_t));
    }
}

static bool rect_contains_rect(wm_rect_t outer, wm_rect_t inner)
{
    return inner.w != 0u && inner.h != 0u &&
           inner.x >= outer.x && inner.y >= outer.y &&
           (int64_t)inner.x + inner.w <= (int64_t)outer.x + outer.w &&
           (int64_t)inner.y + inner.h <= (int64_t)outer.y + outer.h;
}

static bool touches_corner(wm_rect_t bounds, uint32_t radius, wm_rect_t clip)
{
    if (radius == 0u) return false;
    const bool side = clip.x < bounds.x + (int32_t)radius ||
                      clip.x + (int32_t)clip.w > bounds.x + (int32_t)(bounds.w - radius);
    const bool end = clip.y < bounds.y + (int32_t)radius ||
                     clip.y + (int32_t)clip.h > bounds.y + (int32_t)(bounds.h - radius);
    return side && end;
}

static wm_window_t *opaque_clip_anchor(wm_state_t *state, wm_rect_t clip,
                                       wm_layer_t *anchor_layer)
{
    if (!state || !anchor_layer) return NULL;
    for (int layer = (int)WM_LAYER_OVERLAY;
         layer >= (int)WM_LAYER_NORMAL; --layer) {
        for (wm_window_t *w = state->scene.layer_top[layer]; w;
             w = w->z_next) {
            if (!wm_window_on_screen(w) || w->close_requested ||
                !w->surface_opaque || w->visual_alpha < 0.999f ||
                w->visual_scale < 0.999f || w->visual_scale > 1.001f)
                continue;

            wm_rect_t bounds = {
                w->frame.x,
                w->frame.y,
                w->frame.w,
                w->frame.h + (w->is_system ? 0u : state->theme.title_height)
            };
            if (rect_contains_rect(bounds, clip) &&
                !touches_corner(bounds, wm_decoration_radius(state, w), clip)) {
                *anchor_layer = (wm_layer_t)layer;
                return w;
            }
        }
    }
    return NULL;
}

static bool desktop_hidden(wm_state_t *state)
{
    wm_rect_t area = display_bounds(state);
    wm_rect_t dock = wm_taskbar_rect(state);
    if (dock.w != 0u && dock.h != 0u && dock.y > area.y &&
        dock.y < area.y + (int32_t)area.h)
        area.h = (uint32_t)(dock.y - area.y);
    wm_layer_t layer = WM_LAYER_DESKTOP;
    return opaque_clip_anchor(state, area, &layer) != NULL;
}

static void add_spatial_damage(wm_state_t *state)
{
    wm_rect_t screen = display_bounds(state);
    wm_rect_t cover = {0, 0, 0u, 0u};
    uint64_t best = 0u;
    for (int layer = (int)WM_LAYER_OVERLAY;
         layer >= (int)WM_LAYER_NORMAL; --layer) {
        for (wm_window_t *w = state->scene.layer_top[layer]; w;
             w = w->z_next) {
            if (!wm_window_on_screen(w) || w->close_requested ||
                !w->surface_opaque || w->visual_alpha < 0.999f ||
                w->visual_scale < 0.999f || w->visual_scale > 1.001f)
                continue;
            wm_rect_t r = wm_rect_intersection((wm_rect_t){
                w->frame.x, w->frame.y, w->frame.w,
                w->frame.h + (w->is_system ? 0u : state->theme.title_height)
            }, screen);
            uint64_t area = (uint64_t)r.w * r.h;
            if (area > best) {
                best = area;
                cover = r;
            }
        }
    }
    uint32_t inset = state->theme.corner_radius;
    if (best == 0u || cover.w <= 2u * inset || cover.h <= 2u * inset) {
        wm_region_add_full(&state->compositor.damage);
        return;
    }
    cover.x += (int32_t)inset;
    cover.y += (int32_t)inset;
    cover.w -= 2u * inset;
    cover.h -= 2u * inset;
    int32_t sx1 = screen.x + (int32_t)screen.w;
    int32_t sy1 = screen.y + (int32_t)screen.h;
    int32_t cx1 = cover.x + (int32_t)cover.w;
    int32_t cy1 = cover.y + (int32_t)cover.h;
    wm_rect_t strips[4] = {
        {screen.x, screen.y, screen.w, (uint32_t)(cover.y - screen.y)},
        {screen.x, cy1, screen.w, (uint32_t)(sy1 - cy1)},
        {screen.x, cover.y, (uint32_t)(cover.x - screen.x), cover.h},
        {cx1, cover.y, (uint32_t)(sx1 - cx1), cover.h},
    };
    for (uint32_t i = 0u; i < 4u; ++i)
        if (strips[i].w != 0u && strips[i].h != 0u)
            wm_region_add(&state->compositor.damage, strips[i], screen);
}

#define WM_SPATIAL_CPU_BUDGET_MS 45u
#define WM_SPATIAL_CPU_SAMPLES   6u

static void measure_spatial_frame(uint64_t started_ms)
{
    static uint32_t average_ms;
    static uint32_t samples;
    uint64_t now = get_uptime_ms();
    uint32_t took = now > started_ms ? (uint32_t)(now - started_ms) : 0u;
    average_ms = samples == 0u ? took : (average_ms * 3u + took) / 4u;
    if (++samples >= WM_SPATIAL_CPU_SAMPLES &&
        average_ms > WM_SPATIAL_CPU_BUDGET_MS)
        wm_spatial_cpu_give_up();
}

static void draw_scene(wm_state_t *state, wm_canvas_t *canvas)
{
    wm_layer_t anchor_layer = WM_LAYER_DESKTOP;
    wm_window_t *anchor = opaque_clip_anchor(state, canvas->clip,
                                             &anchor_layer);
    bool reached_anchor = anchor == NULL;
    if (!anchor) wm_desktop_draw(state, canvas);
    for (uint32_t layer = WM_LAYER_NORMAL; layer <= WM_LAYER_OVERLAY; ++layer) {
        for (wm_window_t *w = state->scene.layer_bottom[layer]; w; w = w->z_prev) {
            if (!reached_anchor) {
                if (layer != (uint32_t)anchor_layer || w != anchor)
                    continue;
                reached_anchor = true;
            }
            if (!wm_window_on_screen(w) || w->visual_alpha <= 0.0f)
                continue;
            if (!wm_rect_intersects(wm_window_visual_bounds(state, w),
                                    canvas->clip))
                continue;
            wm_decoration_draw_window(state, canvas, w);
        }
    }
}

static void reset_window_damage(wm_state_t *state)
{
    for (uint32_t layer = WM_LAYER_DESKTOP; layer < WM_LAYER_COUNT; ++layer) {
        for (wm_window_t *w = state->scene.layer_bottom[layer]; w; w = w->z_prev)
            wm_region_reset(&w->damage);
    }
}

static void draw_cursor(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!state->scene.cursor_visible) return;
    int32_t x = (int32_t)state->scene.cursor_x;
    int32_t y = (int32_t)state->scene.cursor_y;

    wm_icon_draw_cursor(canvas, x, y, state->scene.cursor_style,
                        WM_CURSOR_FILL, 0xFF000000u);
}

static void draw_cursor_on_shadow(wm_state_t *state)
{
    if (!state->scene.cursor_visible) return;
    wm_canvas_t canvas;
    wm_canvas_init(&canvas, state->compositor.shadow,
                   state->compositor.framebuffer_width,
                   state->compositor.framebuffer_height,
                   state->compositor.framebuffer_width);
    draw_cursor(state, &canvas);
}

static bool cursor_state_changed(const wm_state_t *state)
{
    if (!state) return false;
    const wm_compositor_t *c = &state->compositor;
    return c->previous_cursor_visible != state->scene.cursor_visible ||
           c->previous_cursor_x       != state->scene.cursor_x       ||
           c->previous_cursor_y       != state->scene.cursor_y       ||
           c->previous_cursor_style   != state->scene.cursor_style;
}

static wm_rect_t cursor_damage_rect(uint32_t x, uint32_t y)
{

    return (wm_rect_t){(int32_t)x - 4, (int32_t)y - 4, WM_PX(40u), WM_PX(40u)};
}

static void flush_rect(wm_state_t *state, wm_rect_t rect)
{
    uint32_t *framebuffer = state->compositor.mapped_framebuffer;
    uint32_t width = state->compositor.framebuffer_width;
    uint32_t stride = state->compositor.framebuffer_stride;
    if (stride < width) stride = width;
    if (framebuffer) {
        for (uint32_t row = 0; row < rect.h; ++row) {
            uint32_t src_off =
                (uint32_t)(rect.y + (int32_t)row) * width +
                (uint32_t)rect.x;
            uint32_t dst_off =
                (uint32_t)(rect.y + (int32_t)row) * stride +
                (uint32_t)rect.x;
            memcpy(&framebuffer[dst_off], &state->compositor.shadow[src_off],
                   (size_t)rect.w*sizeof(uint32_t));
        }
        return;
    }
    for (uint32_t row = 0; row < rect.h; ++row) {
        uint32_t y   = (uint32_t)rect.y+row;
        uint32_t off = y*width+(uint32_t)rect.x;
        uint32_t col = 0u;
        while (col < rect.w) {
            uint32_t color = state->compositor.shadow[off+col];
            uint32_t run = 1u;
            while (col+run < rect.w && state->compositor.shadow[off+col+run]==color) ++run;
            draw_fill_rect((uint32_t)rect.x+col, y, run, 1u, color);
            col += run;
        }
    }
}

bool wm_compositor_zoomed(const wm_state_t *state)
{
    return state->zoom > WM_ZOOM_NONE;
}

void wm_compositor_zoom(wm_state_t *state, int32_t steps)
{
    const uint32_t before = state->zoom < WM_ZOOM_NONE ? WM_ZOOM_NONE : state->zoom;
    const int32_t wanted = steps == 0 ? (int32_t)WM_ZOOM_NONE
                                      : (int32_t)before + steps * (int32_t)WM_ZOOM_STEP;
    state->zoom = (uint32_t)wm_max_i32(wm_min_i32(wanted, (int32_t)WM_ZOOM_MAX),
                                       (int32_t)WM_ZOOM_NONE);
    if (state->zoom != before) wm_compositor_damage_all(state);
}

static void flush_zoomed(wm_state_t *state)
{
    static uint32_t *line;
    static uint32_t line_width;
    const wm_compositor_t *c = &state->compositor;
    const uint32_t width = c->framebuffer_width;
    const uint32_t stride = wm_max_u32(c->framebuffer_stride, width);
    if (line_width < width) {
        uint32_t *grown = realloc(line, (size_t)width * sizeof(*line));
        if (!grown) return;
        line = grown;
        line_width = width;
    }
    const uint32_t step = (uint32_t)(((uint64_t)WM_ZOOM_NONE << 16) / state->zoom);
    const uint64_t left = (uint64_t)state->scene.cursor_x * (65536u - step);
    const uint64_t top = (uint64_t)state->scene.cursor_y * (65536u - step);
    uint32_t drawn = UINT32_MAX;
    for (uint32_t y = 0u; y < c->framebuffer_height; ++y) {
        const uint32_t from = (uint32_t)((top + (uint64_t)y * step) >> 16);
        if (from != drawn) {
            const uint32_t *source = &c->shadow[(size_t)from * width];
            uint64_t at = left;
            for (uint32_t x = 0u; x < width; ++x, at += step) line[x] = source[at >> 16];
            drawn = from;
        }
        if (c->mapped_framebuffer) {
            memcpy(&c->mapped_framebuffer[(size_t)y * stride], line,
                   (size_t)width * sizeof(*line));
            continue;
        }
        for (uint32_t x = 0u; x < width;) {
            uint32_t run = 1u;
            while (x + run < width && line[x + run] == line[x]) ++run;
            draw_fill_rect(x, y, run, 1u, line[x]);
            x += run;
        }
    }
}

static void remember_cursor_state(wm_state_t *state)
{
    state->compositor.previous_cursor_x       = state->scene.cursor_x;
    state->compositor.previous_cursor_y       = state->scene.cursor_y;
    state->compositor.previous_cursor_visible = state->scene.cursor_visible;
    state->compositor.previous_cursor_style   = state->scene.cursor_style;
}

static void add_cursor_damage(wm_state_t *state)
{
    wm_compositor_t *c = &state->compositor;
    wm_rect_t bounds = display_bounds(state);

    if (state->scene.cursor_visible && !wm_region_is_empty(&c->damage))
        wm_region_add(&c->damage,
                      cursor_damage_rect(state->scene.cursor_x,
                                         state->scene.cursor_y),
                      bounds);

    if (!cursor_state_changed(state)) return;
    if (c->previous_cursor_visible)
        wm_region_add(&c->damage, cursor_damage_rect(c->previous_cursor_x,
                                                     c->previous_cursor_y),
                      bounds);
    if (state->scene.cursor_visible)
        wm_region_add(&c->damage, cursor_damage_rect(state->scene.cursor_x,
                                                     state->scene.cursor_y),
                      bounds);
}

void wm_compositor_draw_shell(wm_state_t *state, wm_canvas_t *canvas, uint64_t now_ms)
{
    if (wm_lock_active(state)) {
        wm_lock_draw(state, canvas);
        return;
    }
    if (wm_screenshot_selecting()) {
        wm_screenshot_draw(state, canvas);
        return;
    }
    wm_taskbar_draw(state, canvas);
    wm_start_menu_draw(state, canvas);
    wm_notification_draw(state, canvas, now_ms);
    wm_wifi_panel_draw(state, canvas);
    wm_tray_panel_draw(state, canvas);
    wm_menu_draw(state, canvas);
    wm_ime_draw(state, canvas);
    wm_sticky_keys_draw(state, canvas);
}

void wm_compositor_capture(wm_state_t *state, uint32_t *pixels)
{
    const uint32_t width = state->compositor.framebuffer_width;
    const uint32_t height = state->compositor.framebuffer_height;
    wm_compositor_generate_background(state);
    memcpy(pixels, state->compositor.background, (size_t)width * height * sizeof(uint32_t));
    wm_canvas_t canvas;
    wm_canvas_init(&canvas, pixels, width, height, width);
    wm_canvas_set_clip(&canvas, display_bounds(state));
    draw_scene(state, &canvas);
    wm_compositor_draw_shell(state, &canvas, get_uptime_ms());
}

void wm_compositor_render(wm_state_t *state, uint64_t now_ms)
{
    if (!state || !state->compositor.shadow || !state->compositor.background) return;

    bool gpu = wm_gpu_active();
    bool spatial_moved = wm_spatial_needs_frame();
    wm_spatial_frame_done();
    bool present_all = false;
    uint64_t spatial_started = 0u;
    if (gpu) {
        present_all = spatial_moved && !desktop_hidden(state);
    } else if (wm_spatial_cpu_stale() && !desktop_hidden(state)) {
        spatial_started = get_uptime_ms();
        wm_compositor_generate_background(state);
        add_spatial_damage(state);
    }

    add_cursor_damage(state);
    wm_region_t damage = state->compositor.damage;
    if (wm_region_is_empty(&damage) && !present_all) return;
    wm_region_reset(&state->compositor.damage);

    wm_rect_t full = display_bounds(state);
    wm_rect_t rects[WM_MAX_DAMAGE_RECTS];
    uint32_t rect_count = damage.full ? 1u : damage.count;
    if (damage.full) rects[0] = full;
    else memcpy(rects, damage.rects, sizeof(wm_rect_t)*rect_count);

    if (gpu) {
        if (wm_gpu_render(state, rects, rect_count, damage.full, present_all,
                          now_ms)) {
            remember_cursor_state(state);
            return;
        }

        damage.full = true;
        rects[0] = full;
        rect_count = 1u;
    }

    for (uint32_t i = 0; i < rect_count; ++i) {
        wm_rect_t rect = wm_rect_intersection(rects[i], full);
        if (!rect.w || !rect.h) continue;
        copy_background(state, rect);
        wm_canvas_t canvas;
        wm_canvas_init(&canvas, state->compositor.shadow,
                       state->compositor.framebuffer_width,
                       state->compositor.framebuffer_height,
                       state->compositor.framebuffer_width);
        wm_canvas_set_clip(&canvas, rect);
        if (!wm_lock_active(state)) draw_scene(state, &canvas);
        wm_compositor_draw_shell(state, &canvas, now_ms);
    }

    draw_cursor_on_shadow(state);

    if (wm_compositor_zoomed(state)) {
        flush_zoomed(state);
        draw_present();
        remember_cursor_state(state);
        reset_window_damage(state);
        return;
    }

    display_rect_t present_rects[WM_MAX_DAMAGE_RECTS];
    uint32_t present_count = 0u;
    for (uint32_t i = 0; i < rect_count; ++i) {
        wm_rect_t rect = wm_rect_intersection(rects[i], full);
        if (!rect.w || !rect.h) continue;
        flush_rect(state, rect);
        if (present_count < WM_MAX_DAMAGE_RECTS) {
            present_rects[present_count++] =
                (display_rect_t){rect.x, rect.y, rect.w, rect.h};
        }
    }

    if (damage.full) {
        draw_present();
    } else if (present_count != 0u) {
        draw_present_rects(present_rects, present_count);
    }
    remember_cursor_state(state);
    reset_window_damage(state);
    if (spatial_started != 0u) measure_spatial_frame(spatial_started);
}
