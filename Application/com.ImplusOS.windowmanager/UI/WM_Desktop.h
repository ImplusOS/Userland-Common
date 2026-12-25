#pragma once

#include "../Core/WM_State.h"

#define WM_DESKTOP_MAX_ICONS 32u

void        wm_desktop_reload(void);
void        wm_desktop_draw(wm_state_t *state, wm_canvas_t *canvas);

const char *wm_desktop_hit_test(const wm_state_t *state, int32_t x, int32_t y,
                                const char **argument_out);
