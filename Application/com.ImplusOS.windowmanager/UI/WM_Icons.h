#pragma once

#include "../Core/WM_State.h"

typedef enum {
    WM_ICON_MENU = 0,
    WM_ICON_APPS,
    WM_ICON_SEARCH,
    WM_ICON_WIFI,
    WM_ICON_WIFI_OFF,
    WM_ICON_VOLUME,
    WM_ICON_VOLUME_MUTE,
    WM_ICON_IME,
    WM_ICON_NOTIFICATIONS,
    WM_ICON_SETTINGS,
    WM_ICON_POWER,
    WM_ICON_RESTART,
    WM_ICON_FOLDER,
    WM_ICON_DOC,
    WM_ICON_PERSON,
    WM_ICON_CLOSE,
    WM_ICON_MINIMIZE,
    WM_ICON_MAXIMIZE,
    WM_ICON_RESTORE,
    WM_ICON_CHEVRON_UP,
    WM_ICON_TERMINAL,
    WM_ICON_EDIT,
    WM_ICON_ARROW_BACK,
    WM_ICON_MEMORY,
    WM_ICON_LOCK,
    WM_ICON_LOGOUT,
    WM_ICON_SLEEP,
} wm_icon_kind_t;

void wm_icon_draw(wm_canvas_t *canvas, wm_rect_t box,
                  wm_icon_kind_t kind, uint32_t argb);

int32_t wm_icon_kind_from_name(const char *name);

void wm_icon_draw_cursor(wm_canvas_t *canvas, int32_t x, int32_t y,
                         wm_cursor_style_t style, uint32_t fill, uint32_t edge);
