#pragma once

#include "../Core/WM_State.h"
#include "WM_Damage.h"

uint32_t wm_color_blend(uint32_t background, uint32_t foreground);

void wm_canvas_init(wm_canvas_t *canvas, uint32_t *pixels,
                    uint32_t width, uint32_t height, uint32_t stride);
void wm_canvas_set_clip(wm_canvas_t *canvas, wm_rect_t clip);
void wm_canvas_put(wm_canvas_t *canvas, int32_t x, int32_t y, uint32_t color);
void wm_canvas_fill(wm_canvas_t *canvas, wm_rect_t rect, uint32_t color);
void wm_canvas_fill_rounded(wm_canvas_t *canvas, wm_rect_t rect,
                            uint32_t radius, uint32_t color);

void wm_canvas_fill_shape(wm_canvas_t *canvas, wm_rect_t rect,
                          uint32_t top_left, uint32_t top_right,
                          uint32_t bottom_right, uint32_t bottom_left,
                          uint32_t color);

void wm_canvas_stroke_rounded(wm_canvas_t *canvas, wm_rect_t rect,
                              uint32_t radius, uint32_t thickness,
                              uint32_t color);

void wm_canvas_shadow(wm_canvas_t *canvas, wm_rect_t rect, uint32_t radius,
                      uint32_t spread, uint32_t shadow_color, uint8_t opacity);

void wm_canvas_shadow_behind_opaque(wm_canvas_t *canvas, wm_rect_t rect,
                                    uint32_t radius, uint32_t spread,
                                    uint32_t shadow_color, uint8_t opacity);

void wm_canvas_fill_bordered(wm_canvas_t *canvas, wm_rect_t rect,
                             uint32_t radius, uint32_t border, uint32_t fill);

void wm_canvas_popup_surface(wm_canvas_t *canvas, wm_rect_t rect,
                             uint32_t radius, uint32_t spread,
                             uint32_t shadow_color, uint8_t opacity,
                             uint32_t border, uint32_t fill);
void wm_canvas_line(wm_canvas_t *canvas, int32_t x0, int32_t y0,
                    int32_t x1, int32_t y1, uint32_t color);
void wm_canvas_blit(wm_canvas_t *canvas, wm_rect_t destination,
                    const uint32_t *source, uint32_t source_width,
                    uint32_t source_height, uint32_t source_x,
                    uint32_t source_y, uint8_t opacity, bool force_opaque);
void wm_canvas_blit_window(wm_canvas_t *canvas, wm_rect_t destination,
                           const uint32_t *source, uint32_t source_width,
                           uint32_t source_height, uint8_t opacity,
                           bool force_opaque, uint32_t bottom_radius);
void wm_canvas_blit_scaled(wm_canvas_t *canvas, wm_rect_t destination,
                           const uint32_t *source, uint32_t source_width,
                           uint32_t source_height, uint8_t opacity,
                           uint32_t corner_radius);
