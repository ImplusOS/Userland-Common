#include "WM_Spatial.h"

#include "WM_Compositor.h"
#include "WM_Gpu.h"
#include "../Core/WM_Assets.h"
#include "../../../../Userland/API/Source/File.h"
#include "../../../../Userland/API/Source/Serial.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define WM_SPATIAL_DIR \
    "/Userland/com.ImplusOS.windowmanager/Resource/Spatial/"
#define WM_SPATIAL_SCENE     WM_SPATIAL_DIR "scene.conf"
#define WM_SPATIAL_WALLPAPER \
    "/Userland/com.ImplusOS.windowmanager/Resource/Background.png"
/* Presence of this file keeps the wallpaper flat. */
#define WM_SPATIAL_DISABLE_FILE "/var/System/wm-spatial-off"
#define WM_SPATIAL_MANIFEST_MAX 4096u
#define WM_SPATIAL_PATH_MAX     160u

/* How closely the layers follow the pointer: the time constant of the
 * exponential glide toward where it points. */
#define WM_SPATIAL_TAU_MS 160.0f
/* Closer than this to where they are headed, the layers stop. */
#define WM_SPATIAL_SETTLE_PX 0.25f
/* Longest step the glide takes in one go, after a stall. */
#define WM_SPATIAL_MAX_STEP_MS 100.0f

static struct {
    bool have_scene;        /* manifest read and made from this wallpaper */
    bool loaded;            /* every layer decoded */
    bool failed;
    uint32_t next_image;
    wm_spatial_manifest_t manifest;
    uint32_t *images[WM_SPATIAL_MAX_LAYERS];   /* premultiplied */
    uint32_t image_w[WM_SPATIAL_MAX_LAYERS];
    uint32_t image_h[WM_SPATIAL_MAX_LAYERS];

    wm_spatial_geometry_t geometry;
    wm_spatial_plane_t planes[WM_SPATIAL_MAX_LAYERS];
    uint32_t plane_count;
    uint32_t generation;

    float tilt_x;
    float tilt_y;
    bool moving;
    uint64_t last_ms;
    bool cpu_given_up;
    bool frame_due;

    int32_t drawn_dx[WM_SPATIAL_MAX_LAYERS];
    int32_t drawn_dy[WM_SPATIAL_MAX_LAYERS];
    bool drawn_valid;
} s;

static void log_line(const char *text, const char *detail)
{
    serial_write_string("[WM spatial] ");
    serial_write_string(text);
    if (detail) serial_write_string(detail);
    serial_write_string("\n");
}

static void release_planes(void)
{
    for (uint32_t i = 0u; i < WM_SPATIAL_MAX_LAYERS; ++i) {
        free(s.planes[i].pixels);
        memset(&s.planes[i], 0, sizeof(s.planes[i]));
    }
    s.plane_count = 0u;
    memset(&s.geometry, 0, sizeof(s.geometry));
}

static void release_all(void)
{
    release_planes();
    for (uint32_t i = 0u; i < WM_SPATIAL_MAX_LAYERS; ++i) free(s.images[i]);
    memset(&s, 0, sizeof(s));
}

static bool file_exists(const char *path, uint32_t *size)
{
    file_stat_t st;
    memset(&st, 0, sizeof(st));
    if (file_stat(path, &st) < 0 || !st.exists || st.is_dir) return false;
    if (size) *size = st.size;
    return true;
}

void wm_spatial_init(wm_state_t *state)
{
    (void)state;
    uint32_t generation = s.generation;
    release_all();
    s.generation = generation + 1u;

    if (file_exists(WM_SPATIAL_DISABLE_FILE, NULL)) {
        log_line("off: ", WM_SPATIAL_DISABLE_FILE);
        return;
    }
    uint32_t size = 0u;
    if (!file_exists(WM_SPATIAL_SCENE, &size) || size == 0u) return;
    if (size > WM_SPATIAL_MANIFEST_MAX) {
        log_line("scene.conf too large", NULL);
        return;
    }
    char *text = (char *)malloc(size);
    if (!text) return;
    int32_t fd = file_open(WM_SPATIAL_SCENE, 0u);
    int64_t got = fd >= 0 ? file_read(fd, text, size) : -1;
    if (fd >= 0) file_close(fd);
    bool parsed = got > 0 &&
                  wm_spatial_parse(text, (size_t)got, &s.manifest);
    free(text);
    if (!parsed) {
        log_line("scene.conf is not a scene this window manager can draw",
                 NULL);
        return;
    }
    /* A scene cut from another picture would show that picture. */
    uint32_t wallpaper = 0u;
    if (!file_exists(WM_SPATIAL_WALLPAPER, &wallpaper) ||
        (uint64_t)wallpaper != s.manifest.source_bytes) {
        log_line("scene.conf was made from another wallpaper; "
                 "regenerate it with Tools/spatial_wallpaper.py", NULL);
        return;
    }
    s.have_scene = true;
}

/* Fits the decoded layers to a screen. */
static bool prepare(uint32_t width, uint32_t height)
{
    release_planes();
    ++s.generation;
    s.drawn_valid = false;
    s.frame_due = true;
    if (width == 0u || height == 0u) return false;
    wm_spatial_geometry(&s.manifest, width, height, &s.geometry);
    for (uint32_t i = 0u; i < s.manifest.layer_count; ++i) {
        const wm_spatial_layer_desc_t *layer = &s.manifest.layers[i];
        wm_rect_t rect = i == 0u
            ? wm_spatial_overscan(&s.geometry)
            : wm_spatial_plane_rect(&s.geometry, layer->x, layer->y,
                                    s.image_w[i], s.image_h[i]);
        if (rect.w == 0u || rect.h == 0u) continue;   /* off the screen */
        uint64_t bytes = (uint64_t)rect.w * rect.h * sizeof(uint32_t);
        uint32_t *pixels = bytes <= UINT32_MAX
            ? (uint32_t *)malloc((size_t)bytes) : NULL;
        if (!pixels) {
            release_planes();
            return false;
        }
        wm_spatial_resample(&s.geometry, s.images[i], s.image_w[i],
                            s.image_h[i], layer->x, layer->y, i == 0u,
                            pixels, rect);
        wm_spatial_plane_t *plane = &s.planes[s.plane_count++];
        plane->pixels = pixels;
        plane->rect = rect;
        plane->depth = layer->depth;
    }
    /* The back layer has to be there: it is what every other one sits on. */
    if (s.plane_count == 0u || s.planes[0].depth != s.manifest.layers[0].depth) {
        release_planes();
        return false;
    }
    return true;
}

bool wm_spatial_ready(wm_state_t *state)
{
    if (!state || !s.loaded || s.failed) return false;
    uint32_t width = state->compositor.framebuffer_width;
    uint32_t height = state->compositor.framebuffer_height;
    if (s.plane_count != 0u && s.geometry.screen_w == width &&
        s.geometry.screen_h == height)
        return true;
    if (prepare(width, height)) return true;
    log_line("out of memory fitting the layers; the wallpaper stays flat",
             NULL);
    s.failed = true;
    return false;
}

bool wm_spatial_load_step(wm_state_t *state)
{
    if (!state || !s.have_scene || s.loaded || s.failed) return false;
    const wm_spatial_manifest_t *m = &s.manifest;
    if (s.next_image < m->layer_count) {
        uint32_t i = s.next_image++;
        const wm_spatial_layer_desc_t *layer = &m->layers[i];
        char path[WM_SPATIAL_PATH_MAX];
        size_t dir = strlen(WM_SPATIAL_DIR);
        size_t name = strlen(layer->file);
        if (dir + name + 1u > sizeof(path)) {
            s.failed = true;
            return true;
        }
        memcpy(path, WM_SPATIAL_DIR, dir);
        memcpy(path + dir, layer->file, name + 1u);
        uint32_t w = 0u, h = 0u;
        uint32_t *pixels = wm_assets_load_png(path, &w, &h);
        /* The back layer is the whole picture; the others lie inside it. */
        bool fits = pixels &&
            (uint64_t)(uint32_t)layer->x + w <= m->width &&
            (uint64_t)(uint32_t)layer->y + h <= m->height &&
            (i != 0u || (w == m->width && h == m->height));
        if (!fits) {
            free(pixels);
            log_line("cannot use ", path);
            s.failed = true;
            return true;
        }
        wm_spatial_premultiply(pixels, (size_t)w * h);
        s.images[i] = pixels;
        s.image_w[i] = w;
        s.image_h[i] = h;
        return true;
    }

    s.loaded = true;
    if (!wm_spatial_ready(state)) return true;
    log_line("on: ", m->layer_count == 2u ? "2 layers" :
                     m->layer_count == 3u ? "3 layers" :
                     m->layer_count == 4u ? "4 layers" : "1 layer");
    /* Stacked at rest the layers are the picture the flat wallpaper
     * already showed at this zoom: nothing visibly changes here. */
    wm_compositor_generate_background(state);
    wm_compositor_damage_all(state);
    return true;
}

bool wm_spatial_flat_rect(const wm_state_t *state, wm_rect_t *out)
{
    if (!state || !out || !s.have_scene || s.failed) return false;
    wm_spatial_geometry_t g;
    wm_spatial_geometry(&s.manifest, state->compositor.framebuffer_width,
                        state->compositor.framebuffer_height, &g);
    if (g.scale <= 0.0f) return false;
    *out = (wm_rect_t){(int32_t)floorf(g.origin_x + 0.5f),
                       (int32_t)floorf(g.origin_y + 0.5f),
                       (uint32_t)((float)s.manifest.width * g.scale + 0.5f),
                       (uint32_t)((float)s.manifest.height * g.scale + 0.5f)};
    return true;
}

/* ---- motion ---- */

static float farthest_travel(float travel)
{
    float reach = 0.0f;
    for (uint32_t i = 0u; i < s.plane_count; ++i) {
        float d = fabsf(s.planes[i].depth - s.geometry.focus);
        if (d > reach) reach = d;
    }
    return reach * travel;
}

static float clamp_unit(float v)
{
    return v < -1.0f ? -1.0f : v > 1.0f ? 1.0f : v;
}

bool wm_spatial_tick(wm_state_t *state, uint64_t now_ms)
{
    if (!state || !s.loaded || s.failed || s.plane_count == 0u) {
        s.last_ms = now_ms;
        return false;
    }
    float target_x = 0.0f, target_y = 0.0f;
    uint32_t width = state->compositor.framebuffer_width;
    uint32_t height = state->compositor.framebuffer_height;
    bool may_move = wm_gpu_active() || !s.cpu_given_up;
    if (may_move && state->scene.cursor_visible && width && height) {
        target_x = clamp_unit(((float)state->scene.cursor_x + 0.5f) /
                              (float)width * 2.0f - 1.0f);
        target_y = clamp_unit(((float)state->scene.cursor_y + 0.5f) /
                              (float)height * 2.0f - 1.0f);
    }
    float dt = s.last_ms ? (float)(now_ms - s.last_ms) : 0.0f;
    if (dt > WM_SPATIAL_MAX_STEP_MS) dt = WM_SPATIAL_MAX_STEP_MS;
    s.last_ms = now_ms;

    float gap_x = fabsf(target_x - s.tilt_x) *
                  farthest_travel(s.geometry.travel_x);
    float gap_y = fabsf(target_y - s.tilt_y) *
                  farthest_travel(s.geometry.travel_y);
    if (gap_x < WM_SPATIAL_SETTLE_PX && gap_y < WM_SPATIAL_SETTLE_PX) {
        bool changed = s.moving || target_x != s.tilt_x ||
                       target_y != s.tilt_y;
        s.tilt_x = target_x;
        s.tilt_y = target_y;
        s.moving = false;
        if (changed) s.frame_due = true;   /* the final, whole-pixel frame */
        return false;
    }
    s.tilt_x = wm_spatial_ease(s.tilt_x, target_x, dt, WM_SPATIAL_TAU_MS);
    s.tilt_y = wm_spatial_ease(s.tilt_y, target_y, dt, WM_SPATIAL_TAU_MS);
    s.moving = true;
    s.frame_due = true;
    return true;
}

static void offsets(uint32_t index, float *dx, float *dy)
{
    wm_spatial_offset(&s.geometry, s.planes[index].depth, s.tilt_x, s.tilt_y,
                      dx, dy);
}

static void whole_offsets(int32_t *dx, int32_t *dy)
{
    for (uint32_t i = 0u; i < s.plane_count; ++i) {
        float fx, fy;
        offsets(i, &fx, &fy);
        dx[i] = (int32_t)roundf(fx);
        dy[i] = (int32_t)roundf(fy);
    }
}

/* ---- CPU compositor ---- */

void wm_spatial_draw(wm_state_t *state, wm_canvas_t *canvas)
{
    if (!wm_spatial_ready(state) || !canvas) return;
    whole_offsets(s.drawn_dx, s.drawn_dy);
    s.drawn_valid = true;
    wm_spatial_compose(canvas, s.planes, s.plane_count, s.drawn_dx,
                       s.drawn_dy);
}

bool wm_spatial_cpu_stale(void)
{
    if (!s.loaded || s.failed || s.plane_count == 0u) return false;
    if (!s.drawn_valid) return true;
    int32_t dx[WM_SPATIAL_MAX_LAYERS], dy[WM_SPATIAL_MAX_LAYERS];
    whole_offsets(dx, dy);
    for (uint32_t i = 0u; i < s.plane_count; ++i)
        if (dx[i] != s.drawn_dx[i] || dy[i] != s.drawn_dy[i]) return true;
    return false;
}

void wm_spatial_cpu_give_up(void)
{
    if (s.cpu_given_up) return;
    s.cpu_given_up = true;
    s.tilt_x = 0.0f;
    s.tilt_y = 0.0f;
    s.moving = false;
    s.frame_due = true;
    log_line("the CPU compositor cannot keep up; "
             "the layers stay at rest unless the GPU composites", NULL);
}

/* ---- GPU compositor ---- */

uint32_t wm_spatial_generation(void)
{
    return s.generation;
}

uint32_t wm_spatial_plane_count(void)
{
    return s.loaded && !s.failed ? s.plane_count : 0u;
}

const wm_spatial_plane_t *wm_spatial_plane(uint32_t index)
{
    return index < s.plane_count ? &s.planes[index] : NULL;
}

void wm_spatial_plane_offset(uint32_t index, float *dx, float *dy)
{
    float fx = 0.0f, fy = 0.0f;
    if (index < s.plane_count) {
        offsets(index, &fx, &fy);
        if (!s.moving) {
            fx = roundf(fx);
            fy = roundf(fy);
        }
    }
    if (dx) *dx = fx;
    if (dy) *dy = fy;
}

/* ---- both ---- */

bool wm_spatial_needs_frame(void)
{
    return s.frame_due;
}

void wm_spatial_frame_done(void)
{
    s.frame_due = false;
}
