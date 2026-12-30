#include "WM_Gpu.h"

#include "WM_Compositor.h"
#include "WM_Damage.h"
#include "WM_GpuDevice.h"
#include "WM_Raster.h"
#include "WM_Spatial.h"
#include "../Core/WM_Assets.h"
#include "../Decoration/WM_Decoration.h"
#include "../UI/WM_Desktop.h"
#include "../UI/WM_Icons.h"
#include "../UI/WM_Notification.h"
#include "../UI/WM_StartMenu.h"
#include "../UI/WM_Taskbar.h"
#include "../UI/WM_WifiPanel.h"
#include "../IME/WM_Ime.h"
#include "../UI/WM_TrayPanel.h"
#include "../../../../Userland/Source/Syscalls.h"

#include <stdlib.h>
#include <string.h>

#define WM_GPU_TEX_ALIGN     64u
#define WM_GPU_CURSOR_SIZE   128u
#define WM_GPU_CURSOR_PAD    8
#define WM_GPU_TILE          64u
#define WM_GPU_CURSOR_FILL   0xFFFFFFFFu

typedef struct {
    const wm_window_t *window;
    wm_gpu_texture_t texture;
    uint64_t signature;
    bool valid;
    uint32_t seen_frame;
} gpu_window_t;

static struct {
    bool active;
    uint32_t width;
    uint32_t height;
    uint32_t frame;

    wm_gpu_texture_t background;
    bool background_dirty;
    wm_region_t desktop_damage;

    bool background_icons_only;
    wm_gpu_texture_t planes[WM_SPATIAL_MAX_LAYERS];
    uint32_t plane_count;
    uint32_t plane_generation;
    wm_gpu_texture_t overlay;
    uint8_t *overlay_tiles;
    uint32_t tiles_x, tiles_y;
    wm_gpu_texture_t cursor;
    wm_cursor_style_t cursor_style;
    uint64_t cursor_theme;
    bool cursor_valid;

    gpu_window_t windows[WM_MAX_WINDOWS + 1u];
} g;

static uint64_t fnv(uint64_t hash, const void *data, size_t bytes)
{
    const uint8_t *p = (const uint8_t *)data;
    for (size_t i = 0u; i < bytes; ++i) {
        hash ^= p[i];
        hash *= 1099511628211ull;
    }
    return hash;
}

static uint32_t align_up(uint32_t value, uint32_t align)
{
    return (value + align - 1u) / align * align;
}

static void canvas_for(wm_canvas_t *canvas, const wm_gpu_texture_t *t)
{
    wm_canvas_init(canvas, t->pixels, t->width, t->height, t->width);
}

static void release_window_layers(void)
{
    for (uint32_t i = 0u; i <= WM_MAX_WINDOWS; ++i) {
        wm_gpu_texture_release(&g.windows[i].texture);
        memset(&g.windows[i], 0, sizeof(g.windows[i]));
    }
}

static void release_planes(void)
{
    for (uint32_t i = 0u; i < WM_SPATIAL_MAX_LAYERS; ++i)
        wm_gpu_texture_release(&g.planes[i]);
    g.plane_count = 0u;
}

static void release_surfaces(void)
{
    wm_gpu_texture_release(&g.background);
    wm_gpu_texture_release(&g.overlay);
    release_planes();
    free(g.overlay_tiles);
    g.overlay_tiles = NULL;
}

static bool create_surfaces(uint32_t width, uint32_t height)
{
    g.width = width;
    g.height = height;

    if (!wm_gpu_texture_create(&g.background, width, height) ||
        !wm_gpu_texture_create(&g.overlay, width, height)) return false;
    g.tiles_x = (width + WM_GPU_TILE - 1u) / WM_GPU_TILE;
    g.tiles_y = (height + WM_GPU_TILE - 1u) / WM_GPU_TILE;
    g.overlay_tiles = (uint8_t *)calloc((size_t)g.tiles_x * g.tiles_y, 1u);
    if (!g.overlay_tiles) return false;
    g.background_dirty = true;
    return true;
}

static void shutdown_device(void)
{
    release_window_layers();
    wm_gpu_texture_release(&g.cursor);
    release_surfaces();
    wm_gpu_device_close();
    memset(&g, 0, sizeof(g));
}

bool wm_gpu_active(void)
{
    return g.active;
}

bool wm_gpu_init(wm_state_t *state)
{
    if (!state || g.active) return g.active;
    uint32_t width = state->compositor.framebuffer_width;
    uint32_t height = state->compositor.framebuffer_height;
    if (!wm_gpu_device_open(width, height)) return false;
    if (!create_surfaces(width, height) ||
        !wm_gpu_texture_create(&g.cursor, WM_GPU_CURSOR_SIZE, WM_GPU_CURSOR_SIZE) ||
        !wm_gpu_device_scanout()) {
        shutdown_device();
        return false;
    }
    g.active = true;
    return true;
}

void wm_gpu_shutdown(void)
{
    if (wm_gpu_device_is_open()) shutdown_device();
}

void wm_gpu_leave_screen(void)
{
    if (g.active) wm_gpu_device_leave_screen();
}

void wm_gpu_background_changed(void)
{
    g.background_dirty = true;
}

void wm_gpu_desktop_changed(wm_rect_t rect)
{
    if (g.active)
        wm_region_add(&g.desktop_damage, rect, (wm_rect_t){0, 0, g.width, g.height});
}

void wm_gpu_resize(wm_state_t *state)
{
    if (!g.active || !state) return;
    uint32_t width = state->compositor.framebuffer_width;
    uint32_t height = state->compositor.framebuffer_height;
    if (width == g.width && height == g.height) return;
    release_surfaces();
    if (!wm_gpu_device_resize(width, height) ||
        !create_surfaces(width, height) || !wm_gpu_device_scanout())
        shutdown_device();
}

static uint64_t theme_signature(const wm_state_t *state)
{
    uint64_t h = fnv(1469598103934665603ull, &state->theme,
                     sizeof(state->theme));
    return fnv(h, &state->font.loaded, sizeof(state->font.loaded));
}

static uint64_t window_signature(const wm_state_t *state, const wm_window_t *w,
                                 uint64_t theme)
{
    struct {
        uint32_t w, h;
        uint8_t flags[9];
    } key;
    memset(&key, 0, sizeof(key));
    key.w = w->frame.w;
    key.h = w->frame.h;
    key.flags[0] = w->is_system;
    key.flags[1] = w->has_focus;
    key.flags[2] = w->maximized;
    key.flags[3] = w->hover_close;
    key.flags[4] = w->hover_maximize;
    key.flags[5] = w->hover_minimize;
    key.flags[6] = w->surface_opaque;
    key.flags[7] = w->surface != NULL;
    key.flags[8] = (uint8_t)wm_decoration_title_button_count(w);
    uint64_t h = fnv(theme, &key, sizeof(key));
    h = fnv(h, w->title, strnlen(w->title, sizeof(w->title)));
    const wm_launcher_app_t *app = w->is_system ? NULL
                                                : wm_assets_window_app(&state->assets, w);
    const uint32_t *icon = app ? app->icon_pixels : NULL;
    h = fnv(h, &app, sizeof(app));
    return fnv(h, &icon, sizeof(icon));
}

static uint32_t window_margin(const wm_state_t *state, const wm_window_t *w)
{
    return w->is_system ? 0u : state->theme.shadow_size * 2u + 6u;
}

static uint32_t window_title(const wm_state_t *state, const wm_window_t *w)
{
    return w->is_system ? 0u : state->theme.title_height;
}

static void raster_window(wm_state_t *state, wm_window_t *w,
                          wm_gpu_texture_t *t, wm_rect_t region)
{
    region = wm_rect_intersection(region, (wm_rect_t){0, 0, t->width,
                                                      t->height});
    if (region.w == 0u || region.h == 0u) return;
    wm_gpu_texture_clear(t, region);
    wm_canvas_t canvas;
    canvas_for(&canvas, t);
    wm_canvas_set_clip(&canvas, region);

    wm_rect_t frame = w->frame;
    float alpha = w->visual_alpha;
    float scale = w->visual_scale;
    float scale_x = w->visual_scale_x;
    float scale_y = w->visual_scale_y;
    float offset_x = w->visual_offset_x;
    float offset = w->visual_offset_y;
    int32_t margin = (int32_t)window_margin(state, w);
    w->frame.x = margin;
    w->frame.y = margin;
    w->visual_alpha = 1.0f;
    w->visual_scale = 1.0f;
    w->visual_scale_x = 0.0f;
    w->visual_scale_y = 0.0f;
    w->visual_offset_x = 0.0f;
    w->visual_offset_y = 0.0f;
    state->compositor.layer_render = true;
    wm_decoration_draw_window(state, &canvas, w);
    state->compositor.layer_render = false;
    w->frame = frame;
    w->visual_alpha = alpha;
    w->visual_scale = scale;
    w->visual_scale_x = scale_x;
    w->visual_scale_y = scale_y;
    w->visual_offset_x = offset_x;
    w->visual_offset_y = offset;
}

static wm_rect_t content_to_layer(const wm_state_t *state,
                                  const wm_window_t *w, wm_rect_t r)
{
    r = wm_rect_intersection(r, (wm_rect_t){0, 0, w->frame.w, w->frame.h});
    if (w->is_system) return r;
    int32_t m = (int32_t)window_margin(state, w);
    r.x += m + 1;
    r.y += m + (int32_t)window_title(state, w) + 1;
    return r;
}

static bool update_window_layer(wm_state_t *state, wm_window_t *w,
                                uint64_t theme)
{
    gpu_window_t *e = &g.windows[w->id];
    if (e->window != w) {
        e->window = w;
        e->valid = false;
    }
    uint32_t margin = window_margin(state, w);
    uint32_t need_w = w->frame.w + margin * 2u;
    uint32_t need_h = w->frame.h + window_title(state, w) + margin * 2u;
    if (need_w == 0u || need_h == 0u ||
        need_w > WM_GPU_TEX_MAX || need_h > WM_GPU_TEX_MAX) {

        wm_gpu_texture_release(&e->texture);
        e->valid = false;
        return true;
    }

    wm_gpu_texture_t *t = &e->texture;

    if (!t->bo || t->width < need_w || t->height < need_h ||
        (uint64_t)t->width * t->height >
            (uint64_t)align_up(need_w, WM_GPU_TEX_ALIGN) *
            align_up(need_h, WM_GPU_TEX_ALIGN) * 4u) {
        wm_gpu_texture_release(t);
        if (!wm_gpu_texture_create(t,
                wm_min_u32(align_up(need_w, WM_GPU_TEX_ALIGN), WM_GPU_TEX_MAX),
                wm_min_u32(align_up(need_h, WM_GPU_TEX_ALIGN), WM_GPU_TEX_MAX)))
            return false;
        e->valid = false;
    }

    uint64_t signature = window_signature(state, w, theme);
    if (!e->valid || e->signature != signature) {
        if (!wm_gpu_texture_wait_idle(t)) return false;

        wm_rect_t all = {0, 0, need_w + 1u, need_h + 1u};
        raster_window(state, w, t, all);
        if (!wm_gpu_texture_upload(t, all)) return false;
        e->signature = signature;
        e->valid = true;
    } else if (!wm_region_is_empty(&w->damage)) {
        if (!wm_gpu_texture_wait_idle(t)) return false;
        wm_rect_t content = {0, 0, w->frame.w, w->frame.h};
        uint32_t n = w->damage.full ? 1u : w->damage.count;
        for (uint32_t i = 0u; i < n; ++i) {
            wm_rect_t r = content_to_layer(state, w,
                w->damage.full ? content : w->damage.rects[i]);
            raster_window(state, w, t, r);
            if (!wm_gpu_texture_upload(t, r)) return false;
        }
    }
    wm_region_reset(&w->damage);
    return true;
}

static bool update_overlay(wm_state_t *state, const wm_rect_t *rects,
                           uint32_t count, uint64_t now_ms)
{
    wm_gpu_texture_t *t = &g.overlay;
    bool waited = false;
    for (uint32_t i = 0u; i < count; ++i) {
        wm_rect_t r = wm_rect_intersection(rects[i],
                                           (wm_rect_t){0, 0, g.width, g.height});
        if (r.w == 0u || r.h == 0u) continue;
        if (!waited) {
            if (!wm_gpu_texture_wait_idle(t)) return false;
            waited = true;
        }
        wm_gpu_texture_clear(t, r);
        wm_canvas_t canvas;
        canvas_for(&canvas, t);
        wm_canvas_set_clip(&canvas, r);
        wm_compositor_draw_shell(state, &canvas, now_ms);

        bool upload = false;
        uint32_t tx0 = (uint32_t)r.x / WM_GPU_TILE;
        uint32_t ty0 = (uint32_t)r.y / WM_GPU_TILE;
        uint32_t tx1 = ((uint32_t)r.x + r.w - 1u) / WM_GPU_TILE;
        uint32_t ty1 = ((uint32_t)r.y + r.h - 1u) / WM_GPU_TILE;
        for (uint32_t ty = ty0; ty <= ty1; ++ty) {
            for (uint32_t tx = tx0; tx <= tx1; ++tx) {
                wm_rect_t tile = {(int32_t)(tx * WM_GPU_TILE),
                                  (int32_t)(ty * WM_GPU_TILE),
                                  WM_GPU_TILE, WM_GPU_TILE};
                wm_rect_t part = wm_rect_intersection(tile, r);
                bool any = false;
                for (uint32_t row = 0u; row < part.h && !any; ++row) {
                    const uint32_t *p = &t->pixels[
                        ((uint32_t)part.y + row) * t->width + (uint32_t)part.x];
                    for (uint32_t col = 0u; col < part.w; ++col) {
                        if (p[col]) { any = true; break; }
                    }
                }
                uint8_t *flag = &g.overlay_tiles[ty * g.tiles_x + tx];
                bool covered = part.w == WM_GPU_TILE && part.h == WM_GPU_TILE;
                if (*flag || any) upload = true;
                *flag = (uint8_t)(any || (!covered && *flag));
            }
        }
        if (upload && !wm_gpu_texture_upload(t, r)) return false;
    }
    return true;
}

static bool update_cursor(wm_state_t *state, uint64_t theme)
{
    if (g.cursor_valid && g.cursor_style == state->scene.cursor_style &&
        g.cursor_theme == theme) return true;
    wm_gpu_texture_t *t = &g.cursor;
    if (!wm_gpu_texture_wait_idle(t)) return false;
    wm_rect_t all = {0, 0, t->width, t->height};
    wm_gpu_texture_clear(t, all);
    wm_canvas_t canvas;
    canvas_for(&canvas, t);
    wm_icon_draw_cursor(&canvas, WM_GPU_CURSOR_PAD, WM_GPU_CURSOR_PAD,
                        state->scene.cursor_style, WM_GPU_CURSOR_FILL,
                        0xFF000000u);
    if (!wm_gpu_texture_upload(t, all)) return false;
    g.cursor_style = state->scene.cursor_style;
    g.cursor_theme = theme;
    g.cursor_valid = true;
    return true;
}

static void add_window_quad(const wm_state_t *state, const wm_window_t *w)
{
    const gpu_window_t *e = &g.windows[w->id];
    if (!e->valid) return;
    float m = (float)window_margin(state, w);
    float total_h = (float)(w->frame.h + window_title(state, w));
    float tex_w = (float)w->frame.w + 2.0f * m;
    float tex_h = total_h + 2.0f * m;
    const float scale_x = wm_window_scale_x(w);
    const float scale_y = wm_window_scale_y(w);
    float alpha = w->visual_alpha;
    if (alpha > 1.0f) alpha = 1.0f;

    float cx = (float)w->frame.x + (float)w->frame.w * 0.5f + w->visual_offset_x;
    float cy = (float)w->frame.y + total_h * 0.5f + w->visual_offset_y;
    float x0 = (float)w->frame.x - m + w->visual_offset_x;
    float y0 = (float)w->frame.y - m + w->visual_offset_y;
    float qx0 = cx + (x0 - cx) * scale_x;
    float qy0 = cy + (y0 - cy) * scale_y;
    float qx1 = cx + (x0 + tex_w - cx) * scale_x;
    float qy1 = cy + (y0 + tex_h - cy) * scale_y;
    if (scale_x > 0.999f && scale_x < 1.001f && scale_y > 0.999f && scale_y < 1.001f &&
        !w->frame_anim_active) {

        qx0 = x0; qy0 = y0; qx1 = x0 + tex_w; qy1 = y0 + tex_h;
    }
    wm_gpu_frame_quad(&e->texture, qx0, qy0, qx1, qy1,
                      (uint32_t)tex_w, (uint32_t)tex_h, alpha, false);
}

static bool planes_fit(void)
{
    for (uint32_t i = 0u; i < wm_spatial_plane_count(); ++i) {
        const wm_spatial_plane_t *p = wm_spatial_plane(i);
        if (p && (p->rect.w > WM_GPU_TEX_MAX || p->rect.h > WM_GPU_TEX_MAX))
            return false;
    }
    return true;
}

static bool update_planes(void)
{
    uint32_t generation = wm_spatial_generation();
    uint32_t count = wm_spatial_plane_count();
    if (g.plane_count == count && g.plane_generation == generation)
        return true;
    release_planes();
    for (uint32_t i = 0u; i < count; ++i) {
        const wm_spatial_plane_t *p = wm_spatial_plane(i);
        wm_gpu_texture_t *t = &g.planes[i];
        if (!p || !p->pixels) continue;
        if (!wm_gpu_texture_create(t, p->rect.w, p->rect.h)) {
            release_planes();
            return false;
        }
        for (uint32_t row = 0u; row < p->rect.h; ++row)
            memcpy(&t->pixels[row * t->width],
                   &p->pixels[(size_t)row * p->rect.w],
                   (size_t)p->rect.w * sizeof(uint32_t));
        if (!wm_gpu_texture_upload(t, (wm_rect_t){0, 0, p->rect.w, p->rect.h})) {
            release_planes();
            return false;
        }
    }
    g.plane_count = count;
    g.plane_generation = generation;
    return true;
}

static bool paint_background(wm_state_t *state, bool spatial, wm_rect_t rect)
{
    wm_gpu_texture_t *t = &g.background;
    if (spatial) {
        wm_gpu_texture_clear(t, rect);
    } else {
        for (uint32_t row = 0u; row < rect.h; ++row) {
            const size_t y = (size_t)rect.y + row;
            memcpy(&t->pixels[y * t->width + (uint32_t)rect.x],
                   &state->compositor.background[y * g.width + (uint32_t)rect.x],
                   (size_t)rect.w * sizeof(uint32_t));
        }
    }
    wm_canvas_t canvas;
    canvas_for(&canvas, t);
    wm_canvas_set_clip(&canvas, rect);
    wm_desktop_draw(state, &canvas);
    return wm_gpu_texture_upload(t, rect);
}

static bool update_background(wm_state_t *state, bool spatial)
{
    const wm_region_t damage = g.desktop_damage;
    const bool all = g.background_dirty || damage.full;
    if (!all && damage.count == 0u) return true;
    if (!spatial && !state->compositor.background) return true;
    if (!wm_gpu_texture_wait_idle(&g.background)) return false;
    wm_region_reset(&g.desktop_damage);
    g.background_dirty = false;
    if (all) return paint_background(state, spatial, (wm_rect_t){0, 0, g.width, g.height});
    for (uint32_t i = 0u; i < damage.count; ++i)
        if (!paint_background(state, spatial, damage.rects[i])) return false;
    return true;
}

static bool render_frame(wm_state_t *state, const wm_rect_t *rects,
                         uint32_t count, bool full, bool present_all,
                         uint64_t now_ms)
{
    wm_rect_t screen = {0, 0, g.width, g.height};
    uint64_t theme = theme_signature(state);
    ++g.frame;
    wm_gpu_frame_begin();
    if (wm_compositor_zoomed(state)) {
        wm_gpu_frame_view((float)state->zoom / (float)WM_ZOOM_NONE,
                          (float)state->scene.cursor_x, (float)state->scene.cursor_y);
        present_all = true;
    }

    bool spatial = wm_spatial_ready(state) && planes_fit();
    if (spatial) {
        if (!update_planes()) return false;
        for (uint32_t i = 0u; i < g.plane_count; ++i) {
            const wm_spatial_plane_t *p = wm_spatial_plane(i);
            if (!p || !g.planes[i].bo) continue;
            float dx, dy;
            wm_spatial_plane_offset(i, &dx, &dy);
            float x = (float)p->rect.x + dx, y = (float)p->rect.y + dy;
            wm_gpu_frame_quad(&g.planes[i], x, y, x + (float)p->rect.w,
                              y + (float)p->rect.h, p->rect.w, p->rect.h, 1.0f,
                              i == 0u);
        }
    } else if (g.plane_count != 0u) {
        release_planes();
    }
    if (spatial != g.background_icons_only) {
        g.background_icons_only = spatial;
        g.background_dirty = true;
    }
    if (!update_background(state, spatial)) return false;
    wm_gpu_frame_quad(&g.background, 0.0f, 0.0f, (float)g.width, (float)g.height,
                      g.width, g.height, 1.0f, !spatial);

    for (uint32_t layer = WM_LAYER_NORMAL; layer <= WM_LAYER_OVERLAY; ++layer) {
        for (wm_window_t *w = state->scene.layer_bottom[layer]; w;
             w = w->z_prev) {
            if (w->id == 0u || w->id > WM_MAX_WINDOWS) continue;
            if (!wm_window_on_screen(w) || w->visual_alpha <= 0.0f ||
                !w->surface || w->frame.w == 0u || w->frame.h == 0u)
                continue;
            if (!update_window_layer(state, w, theme)) return false;
            g.windows[w->id].seen_frame = g.frame;
            add_window_quad(state, w);
        }
    }

    for (uint32_t id = 1u; id <= WM_MAX_WINDOWS; ++id) {
        gpu_window_t *e = &g.windows[id];
        if (e->texture.bo && e->seen_frame != g.frame) {
            wm_gpu_texture_release(&e->texture);
            memset(e, 0, sizeof(*e));
        }
    }

    for (uint32_t layer = WM_LAYER_DESKTOP; layer < WM_LAYER_COUNT; ++layer)
        for (wm_window_t *w = state->scene.layer_bottom[layer]; w; w = w->z_prev)
            if (w->id == 0u || w->id > WM_MAX_WINDOWS ||
                g.windows[w->id].seen_frame != g.frame)
                wm_region_reset(&w->damage);

    wm_rect_t full_rect = screen;
    if (!update_overlay(state, full ? &full_rect : rects, full ? 1u : count,
                        now_ms))
        return false;
    wm_gpu_frame_quad(&g.overlay, 0.0f, 0.0f, (float)g.width, (float)g.height,
                      g.width, g.height, 1.0f, false);

    if (state->scene.cursor_visible) {
        if (!update_cursor(state, theme)) return false;
        float x = (float)state->scene.cursor_x - (float)WM_GPU_CURSOR_PAD;
        float y = (float)state->scene.cursor_y - (float)WM_GPU_CURSOR_PAD;
        wm_gpu_frame_quad(&g.cursor, x, y, x + (float)WM_GPU_CURSOR_SIZE,
                          y + (float)WM_GPU_CURSOR_SIZE, WM_GPU_CURSOR_SIZE,
                          WM_GPU_CURSOR_SIZE, 1.0f, false);
    }

    if (!wm_gpu_frame_submit()) return false;

    wm_rect_t shown = {0, 0, 0u, 0u};
    if (full || present_all) {
        shown = screen;
    } else {
        int64_t x0 = INT32_MAX, y0 = INT32_MAX, x1 = INT32_MIN, y1 = INT32_MIN;
        for (uint32_t i = 0u; i < count; ++i) {
            wm_rect_t r = wm_rect_intersection(rects[i], screen);
            if (!r.w || !r.h) continue;
            if (r.x < x0) x0 = r.x;
            if (r.y < y0) y0 = r.y;
            if ((int64_t)r.x + r.w > x1) x1 = (int64_t)r.x + r.w;
            if ((int64_t)r.y + r.h > y1) y1 = (int64_t)r.y + r.h;
        }
        if (x1 > x0 && y1 > y0)
            shown = (wm_rect_t){(int32_t)x0, (int32_t)y0,
                                (uint32_t)(x1 - x0), (uint32_t)(y1 - y0)};
    }
    if (shown.w == 0u || shown.h == 0u) return true;
    return wm_gpu_device_present(shown);
}

bool wm_gpu_render(wm_state_t *state, const wm_rect_t *rects, uint32_t count,
                   bool full, bool present_all, uint64_t now_ms)
{
    if (!g.active || !state) return false;
    if (state->compositor.framebuffer_width != g.width ||
        state->compositor.framebuffer_height != g.height) {
        wm_gpu_resize(state);
        if (!g.active) return false;
        full = true;
    }
    if (render_frame(state, rects, count, full, present_all, now_ms))
        return true;
    shutdown_device();
    return false;
}
