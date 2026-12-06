#pragma once

/*
 * Spatial wallpaper: the desktop's counterpart of iOS 26's spatial scenes.
 * The wallpaper is a few depth layers (WM_SpatialScene.h has the format and
 * the geometry) that slide against each other as the pointer moves -- the
 * pointer stands in for the phone's gyroscope, as the viewer's eye.
 *
 * Life cycle:
 *   wm_spatial_init()       at startup: reads the manifest only. With a
 *                           usable scene, the flat wallpaper is drawn at the
 *                           scene's zoom straight away, so nothing jumps
 *                           when the layers take over.
 *   wm_spatial_load_step()  idle-time work: decodes one layer per call;
 *                           with the last one in, the layers become the
 *                           background.
 *   wm_spatial_tick()       every loop: eases the tilt after the pointer.
 *
 * Drawing: the GPU compositor draws every layer as its own textured quad at
 * fractional offsets, so the motion is smooth and costs no CPU raster. The
 * CPU compositor re-stacks the layers into its background at whole-pixel
 * offsets and repaints the screen, which is expensive; it does so only when
 * the desktop is visible, and stops moving the layers altogether when it
 * cannot keep the frame rate.
 *
 * No scene (no Resource/Spatial/scene.conf, one made from a different
 * wallpaper, or /var/System/wm-spatial-off present): the flat wallpaper, as
 * before.
 */

#include "../Core/WM_State.h"
#include "WM_SpatialScene.h"

void wm_spatial_init(wm_state_t *state);
/* True when it did some work. */
bool wm_spatial_load_step(wm_state_t *state);
/* True while the layers are still moving. */
bool wm_spatial_tick(wm_state_t *state, uint64_t now_ms);

/* Where to put the flat wallpaper while the layers load: the scene's
 * picture at rest. False without a scene: draw it as usual. */
bool wm_spatial_flat_rect(const wm_state_t *state, wm_rect_t *out);

/* The layers are loaded and fitted to the current screen (fitting them
 * first if the screen changed size). */
bool wm_spatial_ready(wm_state_t *state);

/* ---- CPU compositor ---- */

/* Stacks the layers into `canvas` at the current whole-pixel offsets and
 * remembers them. */
void wm_spatial_draw(wm_state_t *state, wm_canvas_t *canvas);
/* The whole-pixel offsets moved since the last wm_spatial_draw(). */
bool wm_spatial_cpu_stale(void);
/* Too slow to move the layers on the CPU: they go back to rest and stay. */
void wm_spatial_cpu_give_up(void);

/* ---- GPU compositor ---- */

/* Changes whenever the planes are rebuilt (new size, new scene). */
uint32_t wm_spatial_generation(void);
uint32_t wm_spatial_plane_count(void);
const wm_spatial_plane_t *wm_spatial_plane(uint32_t index);
/* Fractional while moving, whole pixels at rest (texel-exact, no blur). */
void wm_spatial_plane_offset(uint32_t index, float *dx, float *dy);

/* ---- both ---- */

/* The layers moved since the compositor last looked: a frame is due. */
bool wm_spatial_needs_frame(void);
/* Consumed by the compositor's frame. */
void wm_spatial_frame_done(void);
