#pragma once

#include "Core/WM_State.h"

typedef enum {
    LAYER_WALLPAPER = 0,
    LAYER_SHADOW,
    LAYER_WINDOW,
    LAYER_TASKBAR,
    LAYER_MENU,
    LAYER_CURSOR,
    LAYER_COUNT
} layer_id_t;

typedef void (*layer_draw_t)(wm_canvas_t *canvas);

bool layers_open(uint32_t width, uint32_t height);
void layers_close(void);
bool layers_active(void);

bool layers_paint(layer_id_t id, wm_rect_t rect, layer_draw_t draw);
void layers_move(layer_id_t id, int32_t x, int32_t y);
void layers_hide(layer_id_t id);

bool layers_present(void);
