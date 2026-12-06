#include "WM_SpatialScene.h"

#include "WM_Damage.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#define WM_SPATIAL_LINE_MAX   256u
#define WM_SPATIAL_TOKENS_MAX 6u
#define WM_SPATIAL_SIZE_MAX   8192
/* Travel beyond a fifth of the screen is no longer a depth cue but a
 * slide show, and would need as much overscan. */
#define WM_SPATIAL_STRENGTH_MAX 0.2f

/* ---- manifest ---- */

static bool is_blank(char c)
{
    return c == ' ' || c == '\t' || c == '\r';
}

/* Splits `line` in place. Returns the token count, or more than `max` when
 * the line has too many. */
static uint32_t split(char *line, char **tokens, uint32_t max)
{
    uint32_t count = 0u;
    char *p = line;
    for (;;) {
        while (*p && is_blank(*p)) ++p;
        if (!*p || *p == '#') break;
        if (count == max) return max + 1u;
        tokens[count++] = p;
        while (*p && !is_blank(*p)) ++p;
        if (!*p) break;
        *p++ = '\0';
    }
    return count;
}

static bool parse_float(const char *s, float lo, float hi, float *out)
{
    char *end = NULL;
    float value = strtof(s, &end);
    if (!end || end == s || *end != '\0') return false;
    if (!(value >= lo && value <= hi)) return false;   /* NaN fails too */
    *out = value;
    return true;
}

static bool parse_int(const char *s, int64_t lo, int64_t hi, int64_t *out)
{
    char *end = NULL;
    long value = strtol(s, &end, 10);
    if (!end || end == s || *end != '\0') return false;
    if ((int64_t)value < lo || (int64_t)value > hi) return false;
    *out = (int64_t)value;
    return true;
}

/* A file next to the manifest: no directories, nothing hidden. */
static bool copy_name(char *out, const char *name)
{
    size_t length = strlen(name);
    if (length == 0u || length >= WM_SPATIAL_NAME_MAX || name[0] == '.')
        return false;
    for (size_t i = 0u; i < length; ++i)
        if (name[i] == '/' || name[i] == '\\') return false;
    memcpy(out, name, length + 1u);
    return true;
}

static bool parse_line(char *line, wm_spatial_manifest_t *m, bool *versioned)
{
    char *t[WM_SPATIAL_TOKENS_MAX];
    uint32_t n = split(line, t, WM_SPATIAL_TOKENS_MAX);
    if (n == 0u) return true;
    if (n > WM_SPATIAL_TOKENS_MAX) return false;
    int64_t a = 0, b = 0;

    if (strcmp(t[0], "spatial") == 0) {
        if (n != 2u || !parse_int(t[1], 1, 1, &a)) return false;
        *versioned = true;
        return true;
    }
    if (strcmp(t[0], "source") == 0) {
        if (n != 3u || !copy_name(m->source, t[1]) ||
            !parse_int(t[2], 1, INT64_MAX, &a)) return false;
        m->source_bytes = (uint64_t)a;
        return true;
    }
    if (strcmp(t[0], "size") == 0) {
        if (n != 3u || !parse_int(t[1], 1, WM_SPATIAL_SIZE_MAX, &a) ||
            !parse_int(t[2], 1, WM_SPATIAL_SIZE_MAX, &b)) return false;
        m->width = (uint32_t)a;
        m->height = (uint32_t)b;
        return true;
    }
    if (strcmp(t[0], "focus") == 0)
        return n == 2u && parse_float(t[1], 0.0f, 1.0f, &m->focus);
    if (strcmp(t[0], "strength") == 0)
        return n == 3u &&
               parse_float(t[1], 0.0f, WM_SPATIAL_STRENGTH_MAX,
                           &m->strength_x) &&
               parse_float(t[2], 0.0f, WM_SPATIAL_STRENGTH_MAX,
                           &m->strength_y);
    if (strcmp(t[0], "layer") == 0) {
        if (n != 5u || m->layer_count >= WM_SPATIAL_MAX_LAYERS) return false;
        wm_spatial_layer_desc_t *layer = &m->layers[m->layer_count];
        if (!copy_name(layer->file, t[1]) ||
            !parse_float(t[2], 0.0f, 1.0f, &layer->depth) ||
            !parse_int(t[3], 0, WM_SPATIAL_SIZE_MAX - 1, &a) ||
            !parse_int(t[4], 0, WM_SPATIAL_SIZE_MAX - 1, &b)) return false;
        layer->x = (int32_t)a;
        layer->y = (int32_t)b;
        ++m->layer_count;
        return true;
    }
    return true;   /* a later version's key: ignored */
}

bool wm_spatial_parse(const char *text, size_t length,
                      wm_spatial_manifest_t *out)
{
    if (!text || !out) return false;
    memset(out, 0, sizeof(*out));
    out->focus = 0.5f;
    out->strength_x = 0.025f;
    out->strength_y = 0.015f;
    bool versioned = false;

    size_t pos = 0u;
    while (pos < length) {
        char line[WM_SPATIAL_LINE_MAX];
        size_t n = 0u;
        while (pos < length && text[pos] != '\n' && text[pos] != '\0') {
            if (n + 1u >= sizeof(line)) return false;
            line[n++] = text[pos++];
        }
        line[n] = '\0';
        if (!parse_line(line, out, &versioned)) return false;
        if (pos >= length || text[pos] == '\0') break;
        ++pos;                                  /* the '\n' */
    }

    if (!versioned || out->width == 0u || out->height == 0u ||
        out->layer_count == 0u) return false;
    /* The back layer is the whole picture. */
    if (out->layers[0].x != 0 || out->layers[0].y != 0) return false;
    for (uint32_t i = 0u; i < out->layer_count; ++i)
        if ((uint32_t)out->layers[i].x >= out->width ||
            (uint32_t)out->layers[i].y >= out->height) return false;
    return true;
}

/* ---- geometry ---- */

void wm_spatial_geometry(const wm_spatial_manifest_t *m,
                         uint32_t screen_w, uint32_t screen_h,
                         wm_spatial_geometry_t *g)
{
    if (!g) return;
    memset(g, 0, sizeof(*g));
    if (!m || m->width == 0u || m->height == 0u) return;
    g->screen_w = screen_w;
    g->screen_h = screen_h;
    g->focus = m->focus;
    float reach = 0.0f;
    for (uint32_t i = 0u; i < m->layer_count; ++i) {
        float d = fabsf(m->layers[i].depth - m->focus);
        if (d > reach) reach = d;
    }
    g->travel_x = m->strength_x * (float)screen_w;
    g->travel_y = m->strength_y * (float)screen_h;
    g->margin_x = (int32_t)ceilf(reach * g->travel_x);
    g->margin_y = (int32_t)ceilf(reach * g->travel_y);
    float grown_w = (float)screen_w + 2.0f * (float)g->margin_x;
    float grown_h = (float)screen_h + 2.0f * (float)g->margin_y;
    float sx = grown_w / (float)m->width;
    float sy = grown_h / (float)m->height;
    g->scale = sx > sy ? sx : sy;
    g->origin_x = -(float)g->margin_x +
                  (grown_w - (float)m->width * g->scale) * 0.5f;
    g->origin_y = -(float)g->margin_y +
                  (grown_h - (float)m->height * g->scale) * 0.5f;
}

wm_rect_t wm_spatial_overscan(const wm_spatial_geometry_t *g)
{
    if (!g) return (wm_rect_t){0, 0, 0u, 0u};
    return (wm_rect_t){-g->margin_x, -g->margin_y,
                       g->screen_w + 2u * (uint32_t)g->margin_x,
                       g->screen_h + 2u * (uint32_t)g->margin_y};
}

wm_rect_t wm_spatial_plane_rect(const wm_spatial_geometry_t *g,
                                int32_t x, int32_t y, uint32_t w, uint32_t h)
{
    if (!g || g->scale <= 0.0f || w == 0u || h == 0u)
        return (wm_rect_t){0, 0, 0u, 0u};
    float x0 = floorf(g->origin_x + (float)x * g->scale);
    float y0 = floorf(g->origin_y + (float)y * g->scale);
    float x1 = ceilf(g->origin_x + (float)((int64_t)x + w) * g->scale);
    float y1 = ceilf(g->origin_y + (float)((int64_t)y + h) * g->scale);
    wm_rect_t r = {(int32_t)x0, (int32_t)y0,
                   (uint32_t)(x1 - x0), (uint32_t)(y1 - y0)};
    return wm_rect_intersection(r, wm_spatial_overscan(g));
}

/* ---- pixels ---- */

static uint32_t fetch(const uint32_t *image, uint32_t w, uint32_t h,
                      int32_t x, int32_t y, bool clamp)
{
    if (clamp) {
        if (x < 0) x = 0;
        if (y < 0) y = 0;
        if (x >= (int32_t)w) x = (int32_t)w - 1;
        if (y >= (int32_t)h) y = (int32_t)h - 1;
    } else if (x < 0 || y < 0 || x >= (int32_t)w || y >= (int32_t)h) {
        return 0u;
    }
    return image[(uint32_t)y * w + (uint32_t)x];
}

/* Bilinear blend of four premultiplied pixels, weights in 1/256ths. */
static uint32_t bilinear(uint32_t c00, uint32_t c10, uint32_t c01,
                         uint32_t c11, uint32_t fx, uint32_t fy)
{
    uint32_t out = 0u;
    for (uint32_t shift = 0u; shift < 32u; shift += 8u) {
        uint32_t top = ((c00 >> shift) & 0xFFu) * (256u - fx) +
                       ((c10 >> shift) & 0xFFu) * fx;
        uint32_t bottom = ((c01 >> shift) & 0xFFu) * (256u - fx) +
                          ((c11 >> shift) & 0xFFu) * fx;
        uint32_t value = (top * (256u - fy) + bottom * fy + 32768u) >> 16;
        out |= (value > 255u ? 255u : value) << shift;
    }
    return out;
}

void wm_spatial_resample(const wm_spatial_geometry_t *g,
                         const uint32_t *image, uint32_t w, uint32_t h,
                         int32_t x, int32_t y, bool clamp,
                         uint32_t *out, wm_rect_t rect)
{
    if (!g || !image || !out || w == 0u || h == 0u || rect.w == 0u ||
        rect.h == 0u || g->scale <= 0.0f) return;
    int32_t *col_x = (int32_t *)malloc((size_t)rect.w * sizeof(int32_t));
    uint32_t *col_f = (uint32_t *)malloc((size_t)rect.w * sizeof(uint32_t));
    if (!col_x || !col_f) {
        free(col_x);
        free(col_f);
        memset(out, 0, (size_t)rect.w * rect.h * sizeof(uint32_t));
        return;
    }
    /* The centre of screen pixel s is picture coordinate
     * (s + 0.5 - origin) / scale, and image texel i is centred on
     * picture coordinate x + i + 0.5. */
    float inv = 1.0f / g->scale;
    for (uint32_t i = 0u; i < rect.w; ++i) {
        float u = ((float)rect.x + (float)i + 0.5f - g->origin_x) * inv -
                  0.5f - (float)x;
        float base = floorf(u);
        col_x[i] = (int32_t)base;
        col_f[i] = (uint32_t)((u - base) * 256.0f);
        if (col_f[i] > 255u) col_f[i] = 255u;
    }
    for (uint32_t j = 0u; j < rect.h; ++j) {
        float v = ((float)rect.y + (float)j + 0.5f - g->origin_y) * inv -
                  0.5f - (float)y;
        float base = floorf(v);
        int32_t y0 = (int32_t)base;
        uint32_t fy = (uint32_t)((v - base) * 256.0f);
        if (fy > 255u) fy = 255u;
        uint32_t *row = &out[(size_t)j * rect.w];
        if (!clamp && (y0 + 1 < 0 || y0 >= (int32_t)h)) {
            memset(row, 0, (size_t)rect.w * sizeof(uint32_t));
            continue;
        }
        for (uint32_t i = 0u; i < rect.w; ++i) {
            int32_t x0 = col_x[i];
            row[i] = bilinear(fetch(image, w, h, x0, y0, clamp),
                              fetch(image, w, h, x0 + 1, y0, clamp),
                              fetch(image, w, h, x0, y0 + 1, clamp),
                              fetch(image, w, h, x0 + 1, y0 + 1, clamp),
                              col_f[i], fy);
        }
    }
    free(col_x);
    free(col_f);
}

void wm_spatial_offset(const wm_spatial_geometry_t *g, float depth,
                       float tilt_x, float tilt_y, float *dx, float *dy)
{
    float ox = 0.0f, oy = 0.0f;
    if (g) {
        /* The pointer is the viewer's eye: moved right, what is nearer
         * than the focus slides left and what is farther slides right. */
        float d = depth - g->focus;
        ox = -tilt_x * d * g->travel_x;
        oy = -tilt_y * d * g->travel_y;
        float mx = (float)g->margin_x, my = (float)g->margin_y;
        if (ox > mx) ox = mx;
        if (ox < -mx) ox = -mx;
        if (oy > my) oy = my;
        if (oy < -my) oy = -my;
    }
    if (dx) *dx = ox;
    if (dy) *dy = oy;
}

/* Premultiplied "over": dst = src + dst * (1 - src.a), two channels per
 * multiply. A premultiplied channel never exceeds its alpha, so no lane
 * overflows. */
static inline uint32_t over(uint32_t dst, uint32_t src)
{
    uint32_t a = src >> 24;
    if (a == 0u) return dst;
    if (a == 255u) return src;
    uint32_t inv = 255u - a;
    uint32_t rb = (dst & 0x00FF00FFu) * inv + 0x00800080u;
    rb = ((rb + ((rb >> 8) & 0x00FF00FFu)) >> 8) & 0x00FF00FFu;
    uint32_t ag = ((dst >> 8) & 0x00FF00FFu) * inv + 0x00800080u;
    ag = (ag + ((ag >> 8) & 0x00FF00FFu)) & 0xFF00FF00u;
    return src + (rb | ag);
}

void wm_spatial_compose(wm_canvas_t *canvas, const wm_spatial_plane_t *planes,
                        uint32_t count, const int32_t *dx, const int32_t *dy)
{
    if (!canvas || !canvas->pixels || !planes || !dx || !dy) return;
    for (uint32_t i = 0u; i < count; ++i) {
        const wm_spatial_plane_t *p = &planes[i];
        if (!p->pixels || p->rect.w == 0u || p->rect.h == 0u) continue;
        wm_rect_t at = {p->rect.x + dx[i], p->rect.y + dy[i],
                        p->rect.w, p->rect.h};
        wm_rect_t vis = wm_rect_intersection(at, canvas->clip);
        if (vis.w == 0u || vis.h == 0u) continue;
        for (uint32_t row = 0u; row < vis.h; ++row) {
            const uint32_t *src = &p->pixels[
                (size_t)(uint32_t)(vis.y + (int32_t)row - at.y) * p->rect.w +
                (uint32_t)(vis.x - at.x)];
            uint32_t *dst = &canvas->pixels[
                (size_t)(uint32_t)(vis.y + (int32_t)row) * canvas->stride +
                (uint32_t)vis.x];
            if (i == 0u) {
                memcpy(dst, src, (size_t)vis.w * sizeof(uint32_t));
                continue;
            }
            for (uint32_t col = 0u; col < vis.w; ++col)
                dst[col] = over(dst[col], src[col]);
        }
    }
}

void wm_spatial_premultiply(uint32_t *pixels, size_t count)
{
    if (!pixels) return;
    for (size_t i = 0u; i < count; ++i) {
        uint32_t c = pixels[i];
        uint32_t a = c >> 24;
        if (a == 255u) continue;
        if (a == 0u) {
            pixels[i] = 0u;
            continue;
        }
        uint32_t r = (((c >> 16) & 0xFFu) * a + 127u) / 255u;
        uint32_t gr = (((c >> 8) & 0xFFu) * a + 127u) / 255u;
        uint32_t b = ((c & 0xFFu) * a + 127u) / 255u;
        pixels[i] = (a << 24) | (r << 16) | (gr << 8) | b;
    }
}

float wm_spatial_ease(float value, float target, float dt_ms, float tau_ms)
{
    if (dt_ms <= 0.0f) return value;
    if (tau_ms <= 0.0f) return target;
    float k = 1.0f - expf(-dt_ms / tau_ms);
    return value + (target - value) * k;
}
