#pragma once

#include "../../../API/Source/Theme.h"

#include <stdint.h>

#define WM_SCALE_ONE 100u

extern uint32_t g_wm_scale;

void wm_scale_set(uint32_t percent);

static inline uint32_t wm_scaled_u32(uint32_t value)
{
    return value * g_wm_scale / WM_SCALE_ONE;
}

static inline int32_t wm_scaled_i32(int32_t value)
{
    return value * (int32_t)g_wm_scale / (int32_t)WM_SCALE_ONE;
}

static inline float wm_scaled_float(float value)
{
    return value * (float)g_wm_scale / (float)WM_SCALE_ONE;
}

#define WM_PX(value) _Generic((value), \
    uint32_t: wm_scaled_u32,           \
    float: wm_scaled_float,            \
    default: wm_scaled_i32)(value)

#undef THEME_FONT_SMALL
#undef THEME_FONT_BODY
#undef THEME_FONT_LARGE
#undef THEME_FONT_TITLE
#undef THEME_RADIUS_SMALL
#undef THEME_RADIUS
#undef THEME_RADIUS_LARGE
#define THEME_FONT_SMALL   WM_PX(12.0f)
#define THEME_FONT_BODY    WM_PX(14.0f)
#define THEME_FONT_LARGE   WM_PX(16.0f)
#define THEME_FONT_TITLE   WM_PX(22.0f)
#define THEME_RADIUS_SMALL WM_PX(4u)
#define THEME_RADIUS       WM_PX(8u)
#define THEME_RADIUS_LARGE WM_PX(16u)
