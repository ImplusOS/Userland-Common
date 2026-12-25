#pragma once

#include "../Core/WM_State.h"

#define WM_SPATIAL_MAX_LAYERS 4u
#define WM_SPATIAL_NAME_MAX   64u

typedef struct {
    char file[WM_SPATIAL_NAME_MAX];
    float depth;
    int32_t x;
    int32_t y;
} wm_spatial_layer_desc_t;

typedef struct {
    char source[WM_SPATIAL_NAME_MAX];
    uint64_t source_bytes;
    uint32_t width;
    uint32_t height;
    float focus;
    float strength_x;
    float strength_y;
    uint32_t layer_count;
    wm_spatial_layer_desc_t layers[WM_SPATIAL_MAX_LAYERS];
} wm_spatial_manifest_t;

bool wm_spatial_parse(const char *text, size_t length,
                      wm_spatial_manifest_t *out);

typedef struct {
    uint32_t screen_w;
    uint32_t screen_h;
    int32_t margin_x;
    int32_t margin_y;
    float scale;
    float origin_x;
    float origin_y;
    float travel_x;
    float travel_y;
    float focus;
} wm_spatial_geometry_t;

void wm_spatial_geometry(const wm_spatial_manifest_t *m,
                         uint32_t screen_w, uint32_t screen_h,
                         wm_spatial_geometry_t *g);

wm_rect_t wm_spatial_overscan(const wm_spatial_geometry_t *g);

wm_rect_t wm_spatial_plane_rect(const wm_spatial_geometry_t *g,
                                int32_t x, int32_t y, uint32_t w, uint32_t h);

void wm_spatial_resample(const wm_spatial_geometry_t *g,
                         const uint32_t *image, uint32_t w, uint32_t h,
                         int32_t x, int32_t y, bool clamp,
                         uint32_t *out, wm_rect_t rect);

void wm_spatial_offset(const wm_spatial_geometry_t *g, float depth,
                       float tilt_x, float tilt_y, float *dx, float *dy);

typedef struct {
    uint32_t *pixels;
    wm_rect_t rect;
    float depth;
} wm_spatial_plane_t;

void wm_spatial_compose(wm_canvas_t *canvas, const wm_spatial_plane_t *planes,
                        uint32_t count, const int32_t *dx, const int32_t *dy);

void wm_spatial_premultiply(uint32_t *pixels, size_t count);

float wm_spatial_ease(float value, float target, float dt_ms, float tau_ms);
