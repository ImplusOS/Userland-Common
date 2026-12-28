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
    WM_ICON_TRASH,
    WM_ICON_IMAGE,
    WM_ICON_PROGRAM,
    WM_ICON_ARCHIVE,
    WM_ICON_NEW_FOLDER,
    WM_ICON_NEW_FILE,
    WM_ICON_FOLDER_OPEN,
    WM_ICON_CUT,
    WM_ICON_COPY,
    WM_ICON_PASTE,
    WM_ICON_RENAME,
    WM_ICON_REFRESH,
    WM_ICON_GRID,
    WM_ICON_LOOK,
    WM_ICON_SCREEN,
    WM_ICON_UNDO,
    WM_ICON_PIN,
    WM_ICON_FORWARD,
} wm_icon_kind_t;

void wm_icon_draw(wm_canvas_t *canvas, wm_rect_t box,
                  wm_icon_kind_t kind, uint32_t argb);

void wm_icon_draw_app(wm_canvas_t *canvas, wm_rect_t box, const wm_launcher_app_t *app,
                      uint32_t argb, uint8_t opacity);

int32_t wm_icon_kind_from_name(const char *name);

void wm_icon_draw_cursor(wm_canvas_t *canvas, int32_t x, int32_t y,
                         wm_cursor_style_t style, uint32_t fill, uint32_t edge);
