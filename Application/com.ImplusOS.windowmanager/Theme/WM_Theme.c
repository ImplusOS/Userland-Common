#include "WM_Theme.h"

#include "../../../../Userland/API/Source/File.h"

#include <stdlib.h>
#include <string.h>

typedef struct {
    uint32_t title_height;
    uint32_t corner_radius;
    uint32_t shadow_size;
    uint32_t dock_height;
} metrics_t;

uint32_t g_wm_scale = WM_SCALE_ONE;
static metrics_t g_metrics;

void wm_scale_set(uint32_t percent)
{
    g_wm_scale = percent;
}

static void use_metrics(wm_theme_t *theme)
{
    theme->title_height  = WM_PX(g_metrics.title_height);
    theme->corner_radius = WM_PX(g_metrics.corner_radius);
    theme->shadow_size   = WM_PX(g_metrics.shadow_size);
    theme->dock_height   = WM_PX(g_metrics.dock_height);
}

static void wm_theme_set_accent(wm_theme_t *theme, uint32_t accent, bool dark)
{
    if (!theme) return;
    theme_t *t = &theme->color;
    theme_init(t, accent, dark);
    theme_make_grey(t);
}

void wm_theme_set_defaults(wm_theme_t *theme)
{
    if (!theme) return;
    memset(theme, 0, sizeof(*theme));
    wm_theme_set_accent(theme, THEME_ACCENT_DEFAULT, false);
    g_metrics = (metrics_t){WM_TITLE_HEIGHT, WM_CORNER_RADIUS, WM_SHADOW_SIZE, WM_DOCK_HEIGHT};
    use_metrics(theme);
}

void wm_theme_set_dark(wm_theme_t *theme, bool dark)
{
    if (theme && theme->color.dark != dark) {
        wm_theme_set_accent(theme, theme->color.accent, dark);
    }
}

static uint32_t clamp_u32(uint32_t v, uint32_t lo, uint32_t hi)
{
    return v < lo ? lo : v > hi ? hi : v;
}

static uint32_t read_metric(const char *text, const char *key, uint32_t fallback)
{
    size_t key_len = strlen(key);
    for (const char *line = text; line && *line; line = strchr(line, '\n')) {
        while (*line == '\n' || *line == ' ' || *line == '\t') ++line;
        if (strncmp(line, key, key_len) != 0) continue;
        const char *p = line + key_len;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p++ != '=') continue;
        while (*p == ' ' || *p == '\t') ++p;
        if (*p < '0' || *p > '9') return fallback;
        uint32_t v = 0u;
        while (*p >= '0' && *p <= '9' && v < 100000u) v = v * 10u + (uint32_t)(*p++ - '0');
        return v;
    }
    return fallback;
}

bool wm_theme_load(wm_theme_t *theme, const char *path)
{
    if (!theme || !path) return false;
    uint32_t accent = theme->color.accent;
    bool dark = theme->color.dark;
    if (!theme_read_file(path, &accent, &dark)) return false;
    wm_theme_set_accent(theme, accent, dark);

    file_stat_t st;
    if (file_stat(path, &st) < 0 || st.size == 0u || st.size > 65536u) return true;
    int32_t fd = file_open(path, 0);
    if (fd < 0) return true;
    char *text = (char *)malloc((size_t)st.size + 1u);
    int64_t got = text ? file_read(fd, text, st.size) : -1;
    file_close(fd);
    if (got > 0) {
        text[(size_t)got] = '\0';
        g_metrics.title_height = clamp_u32(read_metric(text, "title_height", g_metrics.title_height), 26u, 64u);
        g_metrics.corner_radius = clamp_u32(read_metric(text, "corner_radius", g_metrics.corner_radius), 0u, 28u);
        g_metrics.shadow_size = clamp_u32(read_metric(text, "shadow_size", g_metrics.shadow_size), 0u, 36u);
        g_metrics.dock_height = clamp_u32(read_metric(text, "dock_height", g_metrics.dock_height), 34u, 80u);
        use_metrics(theme);
    }
    free(text);
    return true;
}
