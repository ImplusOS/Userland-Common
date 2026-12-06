#pragma once

/*
 * Spatial wallpaper, the pure part: the scene manifest, where every layer
 * lands on a given screen, and how far it travels for a tilt; resampling a
 * layer onto the screen and stacking the layers in software. No syscalls,
 * so the host unit tests (Tests/WM_SpatialTest.c) run it as is.
 * WM_Spatial.h is the window manager's side.
 *
 * A scene is the wallpaper cut into a few layers by depth, back to front,
 * by Tools/spatial_wallpaper.py, which writes Resource/Spatial/scene.conf:
 *
 *   spatial 1                       format version
 *   source <file> <bytes>           the flat wallpaper it was cut from
 *   size <w> <h>                    that picture's size
 *   focus <depth>                   the depth that stays where it is
 *   strength <x> <y>                travel per unit of (depth - focus) at
 *                                   full tilt, as a fraction of the
 *                                   screen's width / height
 *   layer <file> <depth> <x> <y>    one per layer, back to front: a PNG
 *                                   placed at (x, y) of the picture; depth
 *                                   0 = farthest, 1 = nearest
 *
 * '#' starts a comment. The first layer must cover the whole picture; it is
 * drawn opaque.
 *
 * On a screen, the picture is fitted to cover the screen grown on every
 * side by the farthest any layer can travel (the overscan, a few percent),
 * so no layer ever pulls an edge into view. Stacked at rest, the layers
 * give back the picture: the tool un-mixes their edges for that.
 */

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
    uint32_t width;                 /* the picture */
    uint32_t height;
    float focus;
    float strength_x;
    float strength_y;
    uint32_t layer_count;
    wm_spatial_layer_desc_t layers[WM_SPATIAL_MAX_LAYERS];
} wm_spatial_manifest_t;

/* Reads scene.conf. False when it is not a scene this code can draw: an
 * unknown version, no size, no layer, a layer name with a path in it, or a
 * depth, focus or strength out of range. */
bool wm_spatial_parse(const char *text, size_t length,
                      wm_spatial_manifest_t *out);

/* The scene on one screen. */
typedef struct {
    uint32_t screen_w;
    uint32_t screen_h;
    int32_t margin_x;               /* overscan on each side */
    int32_t margin_y;
    float scale;                    /* screen pixels per picture pixel */
    float origin_x;                 /* the picture's top-left at rest */
    float origin_y;
    float travel_x;                 /* pixels per unit of tilt and of */
    float travel_y;                 /*   (depth - focus)              */
    float focus;
} wm_spatial_geometry_t;

void wm_spatial_geometry(const wm_spatial_manifest_t *m,
                         uint32_t screen_w, uint32_t screen_h,
                         wm_spatial_geometry_t *g);

/* The screen grown by the overscan: everything any layer can ever show. */
wm_rect_t wm_spatial_overscan(const wm_spatial_geometry_t *g);

/* Screen pixels, at rest, that the picture's rect (x, y, w, h) touches,
 * within the overscan. */
wm_rect_t wm_spatial_plane_rect(const wm_spatial_geometry_t *g,
                                int32_t x, int32_t y, uint32_t w, uint32_t h);

/* Resamples `image` -- premultiplied, w x h, lying at (x, y) of the
 * picture -- onto the screen pixels `rect` (from wm_spatial_plane_rect()),
 * bilinearly, into `out` (rect.w x rect.h). Past the image's edge it
 * samples the edge when `clamp` (the back layer), transparency otherwise.
 * Every layer is sampled on the same screen grid, so they stay in register
 * with each other. */
void wm_spatial_resample(const wm_spatial_geometry_t *g,
                         const uint32_t *image, uint32_t w, uint32_t h,
                         int32_t x, int32_t y, bool clamp,
                         uint32_t *out, wm_rect_t rect);

/* How far a layer at `depth` moves, in screen pixels, at a tilt (each axis
 * -1..1; positive = the pointer right of / below the centre). Within the
 * overscan by construction. */
void wm_spatial_offset(const wm_spatial_geometry_t *g, float depth,
                       float tilt_x, float tilt_y, float *dx, float *dy);

/* One layer, ready for the screen. */
typedef struct {
    uint32_t *pixels;               /* premultiplied, rect.w x rect.h */
    wm_rect_t rect;                 /* at rest */
    float depth;
} wm_spatial_plane_t;

/* Stacks the planes, back to front, each moved by (dx[i], dy[i]), into the
 * canvas's clip. The first plane is copied (it is opaque and covers the
 * overscan); the others are blended over it. */
void wm_spatial_compose(wm_canvas_t *canvas, const wm_spatial_plane_t *planes,
                        uint32_t count, const int32_t *dx, const int32_t *dy);

/* Straight to premultiplied alpha, in place. */
void wm_spatial_premultiply(uint32_t *pixels, size_t count);

/* Eases `value` toward `target` over `dt_ms`: exponential, time constant
 * `tau_ms`, so the result does not depend on how often it is called. */
float wm_spatial_ease(float value, float target, float dt_ms, float tau_ms);
