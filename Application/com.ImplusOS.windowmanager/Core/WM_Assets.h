#pragma once

#include "WM_State.h"

bool wm_assets_init_metadata(wm_assets_t *assets);
bool wm_assets_load_next_icon(wm_assets_t *assets);
bool wm_assets_reload_wallpaper(wm_assets_t *assets, const char *path);
uint32_t *wm_assets_load_png(const char *path, uint32_t *width, uint32_t *height);
bool wm_assets_load_logo(wm_assets_t *assets);

int32_t wm_assets_launch(const wm_launcher_app_t *app);

int32_t wm_assets_find_app(const wm_assets_t *assets, const char *path,
                           const char *argument);

bool wm_assets_read_entry(const char *path, wm_launcher_app_t *out);

const wm_launcher_app_t *wm_assets_window_app(const wm_assets_t *assets,
                                              const wm_window_t *window);
