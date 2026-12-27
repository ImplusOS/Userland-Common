#pragma once

#include "../Core/WM_State.h"

#define WM_GPU_TEX_MAX 8192u

typedef struct {
    uint32_t bo;
    uint32_t resource;
    uint32_t view;
    uint32_t width;
    uint32_t height;
    uint32_t bytes;
    uint32_t *pixels;
} wm_gpu_texture_t;

bool wm_gpu_device_open(uint32_t width, uint32_t height);
void wm_gpu_device_close(void);
bool wm_gpu_device_is_open(void);

bool wm_gpu_device_resize(uint32_t width, uint32_t height);

bool wm_gpu_device_scanout(void);
bool wm_gpu_device_scanout_lost(void);
void wm_gpu_device_leave_screen(void);
bool wm_gpu_device_present(wm_rect_t rect);

bool wm_gpu_texture_create(wm_gpu_texture_t *t, uint32_t width, uint32_t height);
void wm_gpu_texture_release(wm_gpu_texture_t *t);
bool wm_gpu_texture_wait_idle(const wm_gpu_texture_t *t);
bool wm_gpu_texture_upload(const wm_gpu_texture_t *t, wm_rect_t rect);
void wm_gpu_texture_clear(const wm_gpu_texture_t *t, wm_rect_t rect);

void wm_gpu_frame_begin(void);
void wm_gpu_frame_view(float scale, float center_x, float center_y);
void wm_gpu_frame_quad(const wm_gpu_texture_t *t, float x0, float y0,
                       float x1, float y1, uint32_t tex_w, uint32_t tex_h,
                       float alpha, bool force_opaque);
bool wm_gpu_frame_submit(void);
