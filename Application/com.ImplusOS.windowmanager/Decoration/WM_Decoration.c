#include "WM_Decoration.h"

#include "../Compositor/WM_Raster.h"
#include "../Core/WM_Assets.h"
#include "../Font/WM_Font.h"
#include "../SceneGraph/WM_Node.h"
#include "../UI/WM_Icons.h"

#include <stdlib.h>
#include <string.h>

#define WM_DECOR_ELEVATION WM_SHADOW_POPUP

#define WM_DECOR_SHADOW_PERCENT 25u

#define BTN_SZ   WM_TITLE_BUTTON_SIZE
#define BTN_GLYPH WM_PX(16u)
#define WM_DECOR_ICON_SIZE WM_PX(16u)

static uint32_t apply_opacity(uint32_t color, uint8_t opacity)
{
    uint32_t alpha = ((color >> 24u) * opacity) / 255u;
    return (color & 0x00FFFFFFu) | (alpha << 24u);
}

static uint32_t title_controls_width(uint32_t count)
{
    return (BTN_SZ + WM_TITLE_BUTTON_GAP) * count + WM_TITLE_BUTTON_MARGIN;
}

uint32_t wm_decoration_title_button_count(const wm_window_t *window)
{
    return window && window->parent_id != 0u ? 1u : (uint32_t)WM_TITLE_BUTTON_COUNT;
}

bool wm_decoration_has_title_buttons(uint32_t frame_width, uint32_t count)
{

    return frame_width >= title_controls_width(count) + WM_DECOR_ICON_SIZE + WM_PX(16u);
}

wm_rect_t wm_decoration_title_button_rect(const wm_state_t *state,
                                          wm_rect_t frame,
                                          wm_title_button_t which)
{
    if (!state || which >= WM_TITLE_BUTTON_COUNT)
        return (wm_rect_t){0, 0, 0, 0};
    uint32_t step = BTN_SZ + WM_TITLE_BUTTON_GAP;
    int32_t right = frame.x + (int32_t)frame.w - (int32_t)WM_TITLE_BUTTON_MARGIN;
    int32_t x = right - (int32_t)BTN_SZ - (int32_t)((uint32_t)which * step);
    int32_t y = frame.y +
        ((int32_t)state->theme.title_height - (int32_t)BTN_SZ) / 2;
    return (wm_rect_t){x, y, BTN_SZ, BTN_SZ};
}

static wm_rect_t visual_frame(const wm_state_t *state, const wm_window_t *window)
{
    uint32_t title      = window->is_system ? 0u : state->theme.title_height;
    uint32_t total_h    = window->frame.h + title;
    uint32_t width      = (uint32_t)((float)window->frame.w * wm_window_scale_x(window));
    uint32_t height     = (uint32_t)((float)total_h     * wm_window_scale_y(window));
    return (wm_rect_t){
        window->frame.x + (int32_t)(((int64_t)window->frame.w - (int64_t)width) / 2) +
            (int32_t)window->visual_offset_x,
        window->frame.y + (int32_t)(((int64_t)total_h - (int64_t)height) / 2) +
            (int32_t)window->visual_offset_y,
        width, height
    };
}

static bool shadow_pixel_visible(uint32_t x, uint32_t y,
                                  uint32_t width, uint32_t height,
                                  uint32_t radius)
{
    if (radius == 0u) return true;
    radius = wm_min_u32(radius, wm_min_u32(width/2u, height/2u));
    uint32_t dx2 = x < radius ?
        radius*2u-(x*2u+1u) :
        (x >= width-radius ? x*2u+1u-(width-radius)*2u : 0u);
    uint32_t dy2 = y < radius ?
        radius*2u-(y*2u+1u) :
        (y >= height-radius ? y*2u+1u-(height-radius)*2u : 0u);
    if (!dx2 || !dy2) return true;
    return dx2*dx2 + dy2*dy2 <= radius*radius*4u;
}

static bool build_shadow_cache(wm_window_t *window,
                                uint32_t frame_w, uint32_t frame_h,
                                uint32_t radius, uint32_t shadow_size,
                                uint8_t theme_alpha)
{
    if (window->shadow_mask &&
        window->shadow_cache_frame_width  == frame_w &&
        window->shadow_cache_frame_height == frame_h &&
        window->shadow_cache_radius       == radius  &&
        window->shadow_cache_size         == shadow_size &&
        window->shadow_cache_alpha        == theme_alpha) return true;

    uint64_t w64 = (uint64_t)frame_w + shadow_size * 2u;
    uint64_t h64 = (uint64_t)frame_h + shadow_size * 3u + WM_PX(6u);
    if (!w64 || !h64 || w64>UINT32_MAX || h64>UINT32_MAX || w64*h64>SIZE_MAX) return false;
    uint32_t W = (uint32_t)w64, H = (uint32_t)h64;
    uint32_t needed = W * H;

    uint8_t *mask = window->shadow_mask;
    if (needed > window->shadow_mask_capacity) {
        uint8_t *grown = (uint8_t *)realloc(window->shadow_mask, needed);
        if (!grown) return false;
        mask = grown;
        window->shadow_mask_capacity = needed;
    }
    memset(mask, 0, needed);

    for (uint32_t layer = shadow_size; layer > 0u; --layer) {
        uint32_t strength = ((shadow_size - layer + 1u) * 40u) /
                            (shadow_size == 0u ? 1u : shadow_size);
        uint32_t alpha = (strength * theme_alpha) / 255u;
        uint32_t rx = shadow_size - layer;
        uint32_t ry = shadow_size - layer / 2u;
        uint32_t rw = frame_w + layer * 2u;
        uint32_t rh = frame_h + layer * 2u;
        uint32_t rr = wm_min_u32(radius + layer,
                                 wm_min_u32(rw / 2u, rh / 2u));
        uint32_t max_y = wm_min_u32(rh, H - ry);
        uint32_t max_x = wm_min_u32(rw, W - rx);
        for (uint32_t y = 0; y < max_y; ++y) {
            uint8_t *row = &mask[(ry + y) * W + rx];
            bool corner_row = y < rr || y >= rh - rr;
            if (!corner_row) {

                for (uint32_t x = 0; x < max_x; ++x)
                    row[x] = (uint8_t)(alpha +
                        ((uint32_t)row[x] * (255u - alpha) + 127u) / 255u);
                continue;
            }
            uint32_t center_start = wm_min_u32(rr, max_x);
            uint32_t center_end = max_x > rr ? max_x - rr : 0u;
            for (uint32_t x = 0; x < max_x; ++x) {
                if (x >= center_start && x < center_end) {
                    row[x] = (uint8_t)(alpha +
                        ((uint32_t)row[x] * (255u - alpha) + 127u) / 255u);
                    continue;
                }
                if (!shadow_pixel_visible(x, y, rw, rh, rr)) continue;
                row[x] = (uint8_t)(alpha +
                    ((uint32_t)row[x] * (255u - alpha) + 127u) / 255u);
            }
        }
    }
    window->shadow_mask              = mask;
    window->shadow_mask_width        = W;
    window->shadow_mask_height       = H;
    window->shadow_cache_frame_width  = frame_w;
    window->shadow_cache_frame_height = frame_h;
    window->shadow_cache_radius       = radius;
    window->shadow_cache_size         = shadow_size;
    window->shadow_cache_alpha        = theme_alpha;
    return true;
}

static void draw_shadow(wm_state_t *state, wm_canvas_t *canvas,
                         wm_window_t *window, wm_rect_t frame, uint8_t opacity)
{
    uint32_t size = state->theme.shadow_size;
    if (!size) return;
    uint32_t key_light = color_alpha(0xFF000000u,
                                     WM_DECOR_SHADOW_PERCENT);
    uint8_t theme_alpha = (uint8_t)(key_light >> 24u);
    int32_t offset_y = (int32_t)(WM_DECOR_ELEVATION * 2u / 5u);

    bool resizing = state->input.resizing &&
        (window->shadow_cache_frame_width != frame.w ||
         window->shadow_cache_frame_height != frame.h);
    if (resizing || !build_shadow_cache(window, frame.w, frame.h,
                             wm_decoration_radius(state, window), size, theme_alpha)) {
        wm_canvas_shadow(canvas, frame, wm_decoration_radius(state, window),
                                   WM_DECOR_ELEVATION, key_light, opacity);
        return;
    }
    uint32_t rgb = key_light & 0x00FFFFFFu;
    int32_t ox = frame.x - (int32_t)size;
    int32_t oy = frame.y - (int32_t)size + offset_y;

    wm_rect_t shadow_bounds = {
        ox, oy, window->shadow_mask_width, window->shadow_mask_height
    };
    wm_rect_t visible = wm_rect_intersection(shadow_bounds, canvas->clip);
    if (visible.w == 0u || visible.h == 0u) return;
    uint32_t start_x = (uint32_t)(visible.x - ox);
    uint32_t start_y = (uint32_t)(visible.y - oy);
    uint32_t end_x = start_x + visible.w;
    uint32_t end_y = start_y + visible.h;
    for (uint32_t y = start_y; y < end_y; ++y)
        for (uint32_t x = start_x; x < end_x; ++x) {
            uint32_t ma = window->shadow_mask[y*window->shadow_mask_width+x];
            if (!ma) continue;
            uint32_t alpha = (ma*(uint32_t)opacity+127u)/255u;
            wm_canvas_put(canvas, ox+(int32_t)x, oy+(int32_t)y, rgb|(alpha<<24u));
        }
}

static bool is_unscaled(const wm_window_t *window)
{
    return !wm_window_is_scaled(window) && !window->frame_anim_active &&
           window->visual_offset_x > -0.5f && window->visual_offset_x < 0.5f &&
           window->visual_offset_y > -0.5f && window->visual_offset_y < 0.5f;
}

static bool rect_contains_rect(wm_rect_t outer, wm_rect_t inner)
{
    return inner.w != 0u && inner.h != 0u &&
           inner.x >= outer.x && inner.y >= outer.y &&
           (int64_t)inner.x + inner.w <= (int64_t)outer.x + outer.w &&
           (int64_t)inner.y + inner.h <= (int64_t)outer.y + outer.h;
}

static void draw_icon_button(wm_canvas_t *canvas, wm_rect_t box,
                             wm_icon_kind_t glyph, bool hovered,
                             uint32_t hover_container, uint32_t glyph_color,
                             uint32_t hover_glyph_color, uint8_t opacity)
{
    if (hovered) {
        wm_canvas_fill_rounded(canvas, box,
            wm_pill_radius(box.w, box.h),
            apply_opacity(hover_container, opacity));
    }
    wm_rect_t inner = {box.x + (int32_t)(box.w - BTN_GLYPH) / 2,
                       box.y + (int32_t)(box.h - BTN_GLYPH) / 2,
                       BTN_GLYPH, BTN_GLYPH};
    wm_icon_draw(canvas, inner, glyph,
                 apply_opacity(hovered ? hover_glyph_color : glyph_color,
                               opacity));
}

static void draw_title_buttons(wm_state_t *state, wm_canvas_t *canvas,
                                const wm_window_t *window, wm_rect_t frame,
                                uint32_t title_container, uint8_t opacity)
{
    const theme_t *th = &state->theme.color;
    uint32_t state_layer = color_mix(title_container, th->text,
                                             THEME_HOVER_PCT);

    if (wm_decoration_title_button_count(window) > (uint32_t)WM_TITLE_BUTTON_MINIMIZE) {
        draw_icon_button(canvas,
            wm_decoration_title_button_rect(state, frame, WM_TITLE_BUTTON_MINIMIZE),
            WM_ICON_MINIMIZE, window->hover_minimize,
            state_layer, th->text_dim, th->text, opacity);
    }

    if (wm_decoration_title_button_count(window) > (uint32_t)WM_TITLE_BUTTON_MAXIMIZE) {
        draw_icon_button(canvas,
            wm_decoration_title_button_rect(state, frame, WM_TITLE_BUTTON_MAXIMIZE),
            window->maximized ? WM_ICON_RESTORE : WM_ICON_MAXIMIZE,
            window->hover_maximize,
            state_layer, th->text_dim, th->text, opacity);
    }

    draw_icon_button(canvas,
        wm_decoration_title_button_rect(state, frame, WM_TITLE_BUTTON_CLOSE),
        WM_ICON_CLOSE, window->hover_close,
        th->accent, th->text_dim, th->on_accent,
        opacity);
}

static void draw_window_icon(wm_state_t *state, wm_canvas_t *canvas,
                             const wm_window_t *window, wm_rect_t frame, uint8_t opacity)
{
    const uint32_t size = WM_DECOR_ICON_SIZE;
    const wm_rect_t box = {frame.x + WM_PX(10),
                           frame.y + 1 + (int32_t)((state->theme.title_height - 1u - size) / 2u),
                           size, size};
    wm_icon_draw_app(canvas, box, wm_assets_window_app(&state->assets, window),
                     state->theme.color.text_dim, opacity);
}

uint32_t wm_decoration_radius(const wm_state_t *state, const wm_window_t *window)
{
    return window->is_system ? 0u : state->theme.corner_radius;
}

static bool touches_bottom_corners(wm_rect_t content, uint32_t radius, wm_rect_t clip)
{
    const int32_t bottom = content.y + (int32_t)content.h - (int32_t)radius;
    if (radius == 0u || clip.y + (int32_t)clip.h <= bottom) return false;
    return clip.x < content.x + (int32_t)radius ||
           clip.x + (int32_t)clip.w > content.x + (int32_t)(content.w - radius);
}

void wm_decoration_draw_window(wm_state_t *state, wm_canvas_t *canvas,
                                wm_window_t *window)
{
    if (!state || !canvas || !window || !wm_window_on_screen(window) ||
        window->visual_alpha <= 0.0f) return;
    const theme_t *th = &state->theme.color;
    uint8_t opacity = (uint8_t)(window->visual_alpha * 255.0f);
    wm_rect_t frame = visual_frame(state, window);
    if (!frame.w || !frame.h) return;
    wm_rect_t visual = wm_window_visual_bounds(state, window);
    if (!wm_rect_intersects(visual, canvas->clip)) return;
    wm_rect_t visual_clip = wm_rect_intersection(visual, canvas->clip);

    if (window->is_system) {
        if (is_unscaled(window)) {
            wm_canvas_blit(canvas, frame, window->surface,
                           window->frame.w, window->frame.h, 0u, 0u,
                           opacity, window->surface_opaque);
        } else {
            wm_canvas_blit_scaled(canvas, frame, window->surface,
                                  window->frame.w, window->frame.h,
                                  opacity, 0u);
        }
        return;
    }

    uint32_t title_h = (uint32_t)((float)state->theme.title_height *
                                   wm_window_scale_y(window));
    if (title_h > frame.h) title_h = frame.h;
    wm_rect_t content = {
        frame.x+1,
        frame.y+(int32_t)title_h+1,
        frame.w>2u?frame.w-2u:frame.w,
        frame.h>title_h+2u?frame.h-title_h-2u:0u
    };

    const uint32_t radius = wm_min_u32(wm_decoration_radius(state, window),
                                       wm_pill_radius(frame.w, frame.h));
    const uint32_t inner_radius = radius > 0u ? radius - 1u : 0u;

    if (is_unscaled(window) && opacity == 255u &&
        !touches_bottom_corners(content, inner_radius, visual_clip) &&
        (window->surface_opaque || !state->compositor.layer_render) &&
        rect_contains_rect(content, visual_clip)) {
        wm_canvas_blit(canvas, content, window->surface,
                       window->frame.w, window->frame.h, 0u, 0u,
                       opacity, window->surface_opaque);
        return;
    }

    draw_shadow(state, canvas, window, frame, opacity);

    wm_canvas_fill_rounded(canvas, frame, radius,
                           apply_opacity(th->border, opacity));
    wm_rect_t inner = {frame.x+1, frame.y+1,
                       frame.w>2u?frame.w-2u:frame.w,
                       frame.h>2u?frame.h-2u:frame.h};
    wm_canvas_fill_rounded(canvas, inner, inner_radius,
                           apply_opacity(th->surface, opacity));

    uint32_t title_container = window->has_focus ? th->surface : th->bg;
    wm_rect_t title_rect = {frame.x+1, frame.y+1,
                             frame.w>2u?frame.w-2u:frame.w, title_h};
    wm_canvas_fill_shape(canvas, title_rect, inner_radius, inner_radius, 0u, 0u,
                         apply_opacity(title_container, opacity));
    wm_canvas_fill(canvas,
        (wm_rect_t){frame.x+1, frame.y+(int32_t)title_h,
                    frame.w>2u?frame.w-2u:frame.w, 1u},
        apply_opacity(th->border, opacity));

    if (content.h) {
        if (is_unscaled(window)) {
            wm_canvas_blit_window(canvas, content, window->surface,
                                  window->frame.w, window->frame.h,
                                  opacity, window->surface_opaque, inner_radius);
        } else {
            wm_canvas_blit_scaled(canvas, content, window->surface,
                                  window->frame.w, window->frame.h, opacity,
                                  radius > 2u ? radius - 2u : 0u);
        }
    }

    draw_window_icon(state, canvas, window, frame, opacity);

    uint32_t buttons = wm_decoration_title_button_count(window);
    uint32_t reserved = title_controls_width(buttons) + WM_DECOR_ICON_SIZE + WM_PX(26u);
    uint32_t text_max = frame.w > reserved + WM_PX(40u) ? frame.w - reserved : 0u;
    if (window->title[0] && text_max != 0u) {
        int32_t text_x = frame.x + WM_PX(10) + (int32_t)WM_DECOR_ICON_SIZE + WM_PX(8);
        float size = THEME_FONT_BODY;
        int32_t text_y = frame.y + 1 +
            ((int32_t)state->theme.title_height - 1 - (int32_t)size) / 2;
        wm_font_draw_weight(&state->font, canvas, text_x, text_y,
                            window->title,
                            apply_opacity(window->has_focus ?
                                th->text : th->text_dim, opacity),
                            size, text_max, TEXT_WEIGHT_MEDIUM);
    }

    if (wm_decoration_has_title_buttons(frame.w, buttons))
        draw_title_buttons(state, canvas, window, frame, title_container, opacity);
}
