#pragma once

#include "../Core/WM_State.h"

void wm_theme_set_defaults(wm_theme_t *theme);

void wm_theme_set_dark(wm_theme_t *theme, bool dark);
bool wm_theme_load(wm_theme_t *theme, const char *path);
