#include "WM_Font.h"

#include "../Compositor/WM_Raster.h"

#include <string.h>

static uint32_t whole_pixels(float pixel_height)
{
    return pixel_height > 0.0f ? (uint32_t)(pixel_height + 0.5f) : 0u;
}

bool wm_font_init(wm_font_t *font)
{
    if (!font) return false;
    memset(font, 0, sizeof(*font));
    font->impl = text_face_open();
    font->loaded = font->impl != NULL;
    return font->loaded;
}

uint32_t wm_font_measure_weight(wm_font_t *font, const char *text, float pixel_height,
                                uint32_t weight)
{
    if (!font || !font->loaded || !text) return 0u;
    const int32_t width = text_face_width(font->impl, text, -1, whole_pixels(pixel_height),
                                          weight);
    return width > 0 ? (uint32_t)width : 0u;
}

uint32_t wm_font_measure(wm_font_t *font, const char *text, float pixel_height)
{
    return wm_font_measure_weight(font, text, pixel_height, TEXT_WEIGHT_REGULAR);
}

static void draw_glyph(wm_canvas_t *canvas, const text_glyph_t *glyph,
                       int32_t x, int32_t y, uint32_t color, int32_t right)
{
    const int32_t clip_x1 = canvas->clip.x + (int32_t)canvas->clip.w;
    const int32_t clip_y1 = canvas->clip.y + (int32_t)canvas->clip.h;
    const int32_t limit = right < clip_x1 ? right : clip_x1;
    const int32_t col0 = canvas->clip.x > x ? canvas->clip.x - x : 0;
    const int32_t col1 = x + glyph->width > limit ? limit - x : glyph->width;
    const int32_t row0 = canvas->clip.y > y ? canvas->clip.y - y : 0;
    const int32_t row1 = y + glyph->height > clip_y1 ? clip_y1 - y : glyph->height;
    const uint32_t rgb = color & 0x00FFFFFFu, opacity = color >> 24u;
    for (int32_t row = row0; row < row1; ++row) {
        const uint8_t *coverage = glyph->coverage + row * glyph->width;
        uint32_t *pixels = canvas->pixels + (int64_t)(y + row) * canvas->stride + x;
        for (int32_t col = col0; col < col1; ++col) {
            const uint32_t alpha = coverage[col] * opacity / 255u;
            if (alpha != 0u) pixels[col] = wm_color_blend(pixels[col], (alpha << 24u) | rgb);
        }
    }
}

void wm_font_draw_weight(wm_font_t *font, wm_canvas_t *canvas,
                         int32_t x, int32_t y, const char *text,
                         uint32_t color, float pixel_height, uint32_t max_width,
                         uint32_t weight)
{
    if (!font || !font->loaded || !canvas || !canvas->pixels || !text) return;
    const uint32_t pixels = whole_pixels(pixel_height);
    const wm_rect_t clip = canvas->clip;
    const int32_t reach = (int32_t)pixels;
    if (pixels == 0u || clip.w == 0u || clip.h == 0u || y + 2 * reach <= clip.y ||
        y - reach >= clip.y + (int32_t)clip.h) return;

    const int32_t baseline = y + text_face_baseline(font->impl, pixels);
    const int32_t right = max_width != 0u && max_width < 0x10000u
                              ? x + (int32_t)max_width : INT32_MAX;
    for (int32_t pen = x; *text && pen - reach < clip.x + (int32_t)clip.w;) {
        const uint32_t codepoint = text_next_codepoint(&text);
        const text_glyph_t *glyph = text_face_glyph(font->impl, codepoint, pixels, weight);
        if (!glyph) continue;
        if (pen + glyph->advance > right) break;
        if (glyph->coverage)
            draw_glyph(canvas, glyph, pen + glyph->left, baseline + glyph->top, color, right);
        pen += glyph->advance;
    }
}

void wm_font_draw(wm_font_t *font, wm_canvas_t *canvas,
                  int32_t x, int32_t y, const char *text,
                  uint32_t color, float pixel_height, uint32_t max_width)
{
    wm_font_draw_weight(font, canvas, x, y, text, color, pixel_height, max_width,
                        TEXT_WEIGHT_REGULAR);
}
