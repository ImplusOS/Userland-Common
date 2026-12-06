/* Host checks for the spatial wallpaper's pure parts (WM_SpatialScene.c):
 * the manifest, the overscan geometry, the offsets a tilt gives, and that
 * the layers resampled and stacked at rest give back the picture. Also
 * checks the scene shipped in Resource/Spatial against the wallpaper. */
#include "../Compositor/WM_Raster.h"
#include "../Compositor/WM_SpatialScene.h"

#include <assert.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>

static bool parse(const char *text, wm_spatial_manifest_t *m)
{
    return wm_spatial_parse(text, strlen(text), m);
}

static const char *const SCENE =
    "# comment line\n"
    "spatial 1\r\n"
    "source Background.png 2381427\n"
    "size 1920 1080\n"
    "focus 0.5025   # trailing comment\n"
    "strength 0.0250 0.0150\n"
    "future-key whatever\n"
    "layer layer0.png 0.0010 0 0\n"
    "layer layer1.png 0.5025 0 582\n"
    "layer layer2.png 0.8163 0 795\n";

static void test_parse(void)
{
    wm_spatial_manifest_t m;
    assert(parse(SCENE, &m));
    assert(strcmp(m.source, "Background.png") == 0);
    assert(m.source_bytes == 2381427u);
    assert(m.width == 1920u && m.height == 1080u);
    assert(fabsf(m.focus - 0.5025f) < 1e-6f);
    assert(fabsf(m.strength_x - 0.025f) < 1e-6f);
    assert(fabsf(m.strength_y - 0.015f) < 1e-6f);
    assert(m.layer_count == 3u);
    assert(strcmp(m.layers[2].file, "layer2.png") == 0);
    assert(m.layers[1].y == 582 && m.layers[2].y == 795);
    assert(fabsf(m.layers[2].depth - 0.8163f) < 1e-6f);

    /* Without a trailing newline, and cut short by a NUL. */
    assert(parse("spatial 1\nsize 4 4\nlayer a.png 0 0 0", &m));
    assert(m.layer_count == 1u);
    const char nul[] = "spatial 1\nsize 4 4\nlayer a.png 0 0 0\0garbage";
    assert(wm_spatial_parse(nul, sizeof(nul) - 1u, &m));

    /* Not drawable. */
    assert(!parse("size 4 4\nlayer a.png 0 0 0\n", &m));            /* no version */
    assert(!parse("spatial 2\nsize 4 4\nlayer a.png 0 0 0\n", &m));
    assert(!parse("spatial 1\nlayer a.png 0 0 0\n", &m));           /* no size */
    assert(!parse("spatial 1\nsize 4 4\n", &m));                    /* no layer */
    assert(!parse("spatial 1\nsize 4 4\nlayer ../a.png 0 0 0\n", &m));
    assert(!parse("spatial 1\nsize 4 4\nlayer d/a.png 0 0 0\n", &m));
    assert(!parse("spatial 1\nsize 4 4\nlayer a.png 1.5 0 0\n", &m));
    assert(!parse("spatial 1\nsize 4 4\nlayer a.png nan 0 0\n", &m));
    assert(!parse("spatial 1\nsize 4 4\nlayer a.png 0 1 0\n", &m)); /* back not at 0,0 */
    assert(!parse("spatial 1\nsize 4 4\nlayer a.png 0 0 0\n"
                  "layer b.png 0.5 0 4\n", &m));                    /* off the picture */
    assert(!parse("spatial 1\nsize 4 4\nlayer a.png 0 0 0\n"
                  "layer b.png 0.1 0 0\nlayer c.png 0.2 0 0\n"
                  "layer d.png 0.3 0 0\nlayer e.png 0.4 0 0\n", &m)); /* 5 layers */
    assert(!parse("spatial 1\nsize 4 4\nstrength 0.9 0\n"
                  "layer a.png 0 0 0\n", &m));
    assert(!parse("spatial 1\nsize 4 x4\nlayer a.png 0 0 0\n", &m));
}

static void test_geometry(void)
{
    wm_spatial_manifest_t m;
    assert(parse(SCENE, &m));
    wm_spatial_geometry_t g;
    wm_spatial_geometry(&m, 1920u, 1080u, &g);
    /* Farthest from the focus: the back layer, 0.5015 away. */
    assert(fabsf(g.travel_x - 48.0f) < 1e-3f);
    assert(fabsf(g.travel_y - 16.2f) < 1e-3f);
    assert(g.margin_x == 25 && g.margin_y == 9);
    wm_rect_t over = wm_spatial_overscan(&g);
    assert(over.x == -25 && over.y == -9 && over.w == 1970u && over.h == 1098u);
    /* The picture covers the overscan, centred. */
    assert(g.origin_x <= -25.0f + 1e-3f && g.origin_y <= -9.0f + 1e-3f);
    assert(g.origin_x + 1920.0f * g.scale >= 1945.0f - 1e-3f);
    assert(g.origin_y + 1080.0f * g.scale >= 1089.0f - 1e-3f);
    assert(fabsf((g.origin_x + 1920.0f * g.scale * 0.5f) - 960.0f) < 1e-2f);

    /* Full tilt never pulls an edge into view; nearer than the focus goes
     * against the pointer, farther goes with it. */
    for (uint32_t i = 0u; i < m.layer_count; ++i) {
        for (int corner = 0; corner < 4; ++corner) {
            float tx = (corner & 1) ? 1.0f : -1.0f;
            float ty = (corner & 2) ? 1.0f : -1.0f;
            float dx, dy;
            wm_spatial_offset(&g, m.layers[i].depth, tx, ty, &dx, &dy);
            assert(fabsf(dx) <= (float)g.margin_x);
            assert(fabsf(dy) <= (float)g.margin_y);
        }
    }
    float dx, dy;
    wm_spatial_offset(&g, 0.8163f, 1.0f, 0.0f, &dx, &dy);
    assert(dx < -10.0f && dy == 0.0f);
    wm_spatial_offset(&g, 0.001f, 1.0f, 0.0f, &dx, &dy);
    assert(dx > 20.0f);
    wm_spatial_offset(&g, m.focus, 1.0f, 1.0f, &dx, &dy);
    assert(dx == 0.0f && dy == 0.0f);

    /* A layer's plane covers its part of the picture. */
    wm_rect_t r = wm_spatial_plane_rect(&g, 0, 795, 1920u, 285u);
    assert(r.x == -25 && r.y <= (int32_t)(g.origin_y + 795.0f * g.scale));
    assert(r.y + (int32_t)r.h == 1089);   /* clipped to the overscan */
}

/* Premultiplied "over", the long way. */
static uint32_t over_ref(uint32_t dst, uint32_t src)
{
    uint32_t a = src >> 24, out = 0u;
    for (uint32_t sh = 0u; sh < 32u; sh += 8u) {
        uint32_t c = ((src >> sh) & 0xFFu) +
                     (((dst >> sh) & 0xFFu) * (255u - a) + 127u) / 255u;
        out |= (c > 255u ? 255u : c) << sh;
    }
    return out;
}

/* A picture whose screen is the picture: no travel, scale 1. */
static void unit_geometry(wm_spatial_manifest_t *m, wm_spatial_geometry_t *g,
                          uint32_t w, uint32_t h)
{
    char text[256];
    snprintf(text, sizeof(text),
             "spatial 1\nsize %u %u\nstrength 0 0\nfocus 0\n"
             "layer back.png 0 0 0\nlayer front.png 1 2 3\n", w, h);
    assert(parse(text, m));
    wm_spatial_geometry(m, w, h, g);
    assert(g->margin_x == 0 && g->margin_y == 0);
    assert(g->scale == 1.0f && g->origin_x == 0.0f && g->origin_y == 0.0f);
}

static void test_rest_is_the_picture(void)
{
    enum { W = 12, H = 10, FW = 5, FH = 4 };
    wm_spatial_manifest_t m;
    wm_spatial_geometry_t g;
    unit_geometry(&m, &g, W, H);

    uint32_t back[W * H], front[FW * FH];
    for (uint32_t i = 0u; i < W * H; ++i)
        back[i] = 0xFF000000u | (i * 0x010203u & 0x00FFFFFFu);
    for (uint32_t i = 0u; i < FW * FH; ++i)
        front[i] = (i & 1u) ? 0x80402010u : 0xFF00FF00u;  /* premultiplied */

    wm_spatial_plane_t planes[2];
    planes[0].rect = wm_spatial_overscan(&g);
    planes[1].rect = wm_spatial_plane_rect(&g, 2, 3, FW, FH);
    assert(planes[1].rect.x == 2 && planes[1].rect.y == 3 &&
           planes[1].rect.w == FW && planes[1].rect.h == FH);
    for (uint32_t i = 0u; i < 2u; ++i) {
        planes[i].pixels = malloc((size_t)planes[i].rect.w *
                                  planes[i].rect.h * sizeof(uint32_t));
        assert(planes[i].pixels);
    }
    wm_spatial_resample(&g, back, W, H, 0, 0, true, planes[0].pixels,
                        planes[0].rect);
    wm_spatial_resample(&g, front, FW, FH, 2, 3, false, planes[1].pixels,
                        planes[1].rect);
    /* At scale 1 the samples land on texel centres: copies. */
    assert(memcmp(planes[0].pixels, back, sizeof(back)) == 0);
    assert(memcmp(planes[1].pixels, front, sizeof(front)) == 0);

    uint32_t screen[W * H];
    memset(screen, 0xAB, sizeof(screen));
    wm_canvas_t canvas;
    wm_canvas_init(&canvas, screen, W, H, W);
    int32_t dx[2] = {0, 0}, dy[2] = {0, 0};
    wm_spatial_compose(&canvas, planes, 2u, dx, dy);
    for (uint32_t y = 0u; y < H; ++y) {
        for (uint32_t x = 0u; x < W; ++x) {
            uint32_t want = back[y * W + x];
            if (x >= 2u && x < 2u + FW && y >= 3u && y < 3u + FH)
                want = over_ref(want, front[(y - 3u) * FW + (x - 2u)]);
            uint32_t got = screen[y * W + x];
            for (uint32_t sh = 0u; sh < 32u; sh += 8u) {
                int d = (int)((got >> sh) & 0xFFu) - (int)((want >> sh) & 0xFFu);
                assert(d >= -1 && d <= 1);
            }
        }
    }

    /* Moved, the front layer uncovers the back one and clips at the
     * canvas: nothing is written outside the clip. */
    wm_canvas_set_clip(&canvas, (wm_rect_t){0, 0, W, 2});
    dx[1] = 7; dy[1] = -2;
    uint32_t before = screen[5 * W + 5];
    wm_spatial_compose(&canvas, planes, 2u, dx, dy);
    assert(screen[5 * W + 5] == before);
    free(planes[0].pixels);
    free(planes[1].pixels);
}

static void test_resample_edges(void)
{
    /* Upscaled 2x: a transparent layer fades out past its edge instead of
     * smearing, the clamped back layer does not. */
    wm_spatial_manifest_t m;
    assert(parse("spatial 1\nsize 4 4\nstrength 0 0\nfocus 0\n"
                 "layer back.png 0 0 0\nlayer front.png 1 1 1\n", &m));
    wm_spatial_geometry_t g;
    wm_spatial_geometry(&m, 8u, 8u, &g);
    assert(g.scale == 2.0f);
    uint32_t front[2 * 2] = {0xFFFFFFFFu, 0xFFFFFFFFu,
                             0xFFFFFFFFu, 0xFFFFFFFFu};
    wm_rect_t r = wm_spatial_plane_rect(&g, 1, 1, 2u, 2u);
    assert(r.x == 2 && r.y == 2 && r.w == 4u && r.h == 4u);
    uint32_t out[16];
    wm_spatial_resample(&g, front, 2u, 2u, 1, 1, false, out, r);
    assert((out[0] >> 24) < 255u && (out[0] >> 24) > 0u);   /* edge: partial */
    assert(out[5] == 0xFFFFFFFFu);                           /* inside */
    wm_spatial_resample(&g, front, 2u, 2u, 1, 1, true, out, r);
    for (uint32_t i = 0u; i < 16u; ++i) assert(out[i] == 0xFFFFFFFFu);
}

static void test_premultiply_and_ease(void)
{
    uint32_t px[3] = {0x80FF8000u, 0x00FFFFFFu, 0xFF123456u};
    wm_spatial_premultiply(px, 3u);
    assert(px[0] == 0x80804000u);
    assert(px[1] == 0u);
    assert(px[2] == 0xFF123456u);

    /* Time-step independent: two 10 ms steps land where one 20 ms does. */
    float a = wm_spatial_ease(wm_spatial_ease(0.0f, 1.0f, 10.0f, 160.0f),
                              1.0f, 10.0f, 160.0f);
    float b = wm_spatial_ease(0.0f, 1.0f, 20.0f, 160.0f);
    assert(fabsf(a - b) < 1e-5f);
    assert(wm_spatial_ease(0.3f, 1.0f, 0.0f, 160.0f) == 0.3f);
    assert(wm_spatial_ease(0.3f, 1.0f, 5.0f, 0.0f) == 1.0f);
    assert(wm_spatial_ease(0.0f, 1.0f, 5000.0f, 160.0f) > 0.999f);
}

/* The scene shipped with the window manager parses and was cut from the
 * wallpaper shipped next to it. */
static void test_shipped_scene(void)
{
    FILE *f = fopen("Resource/Spatial/scene.conf", "rb");
    if (!f) {
        puts("WM_SpatialTest: no Resource/Spatial/scene.conf, skipped");
        return;
    }
    char text[4096];
    size_t n = fread(text, 1u, sizeof(text), f);
    fclose(f);
    wm_spatial_manifest_t m;
    assert(wm_spatial_parse(text, n, &m));
    char path[128];
    snprintf(path, sizeof(path), "Resource/%s", m.source);
    struct stat st;
    assert(stat(path, &st) == 0);
    assert((uint64_t)st.st_size == m.source_bytes);
    for (uint32_t i = 0u; i < m.layer_count; ++i) {
        snprintf(path, sizeof(path), "Resource/Spatial/%s", m.layers[i].file);
        assert(stat(path, &st) == 0);
    }
}

int main(void)
{
    test_parse();
    test_geometry();
    test_rest_is_the_picture();
    test_resample_edges();
    test_premultiply_and_ease();
    test_shipped_scene();
    puts("WM_SpatialTest: all checks passed");
    return 0;
}
