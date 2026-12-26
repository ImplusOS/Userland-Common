#include "Layers.h"

#include <string.h>

#include "Compositor/WM_Damage.h"
#include "Compositor/WM_GpuDevice.h"
#include "Compositor/WM_Raster.h"

typedef struct {
    wm_gpu_texture_t texture;
    wm_rect_t rect;
    bool visible;
} layer_t;

static struct {
    bool active;
    bool shown;
    wm_rect_t screen;
    wm_rect_t damage;
    layer_t layers[LAYER_COUNT];
} s;

static void damage(wm_rect_t rect)
{
    rect = wm_rect_intersection(rect, s.screen);
    if (!rect.w || !rect.h) return;
    s.damage = s.damage.w ? wm_rect_union(s.damage, rect) : rect;
}

bool layers_open(uint32_t width, uint32_t height)
{
    layers_close();
    if (!wm_gpu_device_open(width, height)) return false;
    s.screen = (wm_rect_t){ 0, 0, width, height };
    s.active = true;
    return true;
}

void layers_close(void)
{
    if (!s.active) return;
    for (uint32_t i = 0u; i < LAYER_COUNT; ++i)
        wm_gpu_texture_release(&s.layers[i].texture);
    wm_gpu_device_close();
    memset(&s, 0, sizeof(s));
}

bool layers_active(void)
{
    return s.active;
}

bool layers_paint(layer_id_t id, wm_rect_t rect, layer_draw_t draw)
{
    if (!s.active) return false;
    layer_t *l = &s.layers[id];
    rect = wm_rect_intersection(rect, s.screen);
    if (!rect.w || !rect.h) {
        layers_hide(id);
        return true;
    }

    wm_gpu_texture_t *t = &l->texture;
    if (t->width != rect.w || t->height != rect.h) {
        wm_gpu_texture_release(t);
        if (!wm_gpu_texture_create(t, rect.w, rect.h)) return false;
    } else if (!wm_gpu_texture_wait_idle(t)) {
        return false;
    }

    wm_rect_t all = { 0, 0, rect.w, rect.h };
    wm_gpu_texture_clear(t, all);

    uintptr_t skip = ((uintptr_t)(uint32_t)rect.y * rect.w + (uint32_t)rect.x) *
                     sizeof(uint32_t);
    wm_canvas_t canvas;
    wm_canvas_init(&canvas, (uint32_t *)((uintptr_t)t->pixels - skip),
                   s.screen.w, s.screen.h, rect.w);
    wm_canvas_set_clip(&canvas, rect);
    draw(&canvas);
    if (!wm_gpu_texture_upload(t, all)) return false;

    if (l->visible) damage(l->rect);
    l->rect = rect;
    l->visible = true;
    damage(rect);
    return true;
}

void layers_move(layer_id_t id, int32_t x, int32_t y)
{
    layer_t *l = &s.layers[id];
    if (!l->visible || (l->rect.x == x && l->rect.y == y)) return;
    damage(l->rect);
    l->rect.x = x;
    l->rect.y = y;
    damage(l->rect);
}

void layers_hide(layer_id_t id)
{
    layer_t *l = &s.layers[id];
    if (!l->visible) return;
    damage(l->rect);
    l->visible = false;
}

bool layers_present(void)
{
    if (!s.active) return false;
    if (!s.damage.w || !s.damage.h) return true;

    wm_gpu_frame_begin();
    for (uint32_t i = 0u; i < LAYER_COUNT; ++i) {
        const layer_t *l = &s.layers[i];
        if (!l->visible) continue;
        float x = (float)l->rect.x, y = (float)l->rect.y;
        wm_gpu_frame_quad(&l->texture, x, y, x + (float)l->rect.w,
                          y + (float)l->rect.h, l->rect.w, l->rect.h, 1.0f,
                          i == LAYER_WALLPAPER);
    }
    if (!wm_gpu_frame_submit()) return false;

    if (!s.shown) {
        if (!wm_gpu_device_scanout()) return false;
        s.shown = true;
        s.damage = s.screen;
    }
    if (!wm_gpu_device_present(s.damage) || wm_gpu_device_scanout_lost())
        return false;
    s.damage = (wm_rect_t){ 0, 0, 0u, 0u };
    return true;
}
