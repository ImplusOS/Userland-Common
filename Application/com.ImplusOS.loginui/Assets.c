/*
 * The one piece of the window manager's Core/WM_Assets.c the login screen
 * needs: its PNG loader. The WM's icons (UI/WM_Icons.c, compiled in from the
 * window manager's tree) read their pointer image through it, and the
 * wallpaper and the Start-button logo come through it here too.
 */

#include <stddef.h>
#include <stdint.h>
#include <stdlib.h>
#include <string.h>

#include "File.h"
#include "Core/WM_Assets.h"

static void *login_realloc_sized(void *pointer, size_t old_size, size_t new_size)
{
    if (new_size == 0u) {
        free(pointer);
        return NULL;
    }
    void *replacement = malloc(new_size);
    if (!replacement) return NULL;
    if (pointer) {
        memcpy(replacement, pointer, old_size < new_size ? old_size : new_size);
        free(pointer);
    }
    return replacement;
}

/* stb declares its unused entry points static; GCC reports those at the end
 * of the file, past any push/pop. */
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wtype-limits"
#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_ONLY_PNG
#define STBI_MALLOC(size) malloc(size)
#define STBI_REALLOC(pointer, size) login_realloc_sized(pointer, 0u, size)
#define STBI_REALLOC_SIZED(pointer, old_size, size) \
    login_realloc_sized(pointer, old_size, size)
#define STBI_FREE(pointer) free(pointer)
#include "Header/stb_image.h"
#pragma GCC diagnostic pop

/* ARGB pixels (free() them), as the window manager's loader returns. */
uint32_t *wm_assets_load_png(const char *path, uint32_t *width, uint32_t *height)
{
    if (!path || !width || !height) return NULL;
    file_stat_t st;
    if (file_stat(path, &st) < 0 || !st.exists || st.is_dir ||
        st.size == 0u || st.size > 64u * 1024u * 1024u)
        return NULL;
    int32_t fd = file_open(path, 0);
    if (fd < 0) return NULL;
    uint8_t *encoded = malloc(st.size);
    if (!encoded) {
        (void)file_close(fd);
        return NULL;
    }
    uint32_t got = 0u;
    while (got < st.size) {
        int64_t n = file_read(fd, encoded + got, st.size - got);
        if (n <= 0) break;
        got += (uint32_t)n;
    }
    (void)file_close(fd);
    if (got != st.size) {
        free(encoded);
        return NULL;
    }

    int w = 0, h = 0, channels = 0;
    uint8_t *rgba = stbi_load_from_memory(encoded, (int)st.size, &w, &h, &channels, 4);
    free(encoded);
    if (!rgba || w <= 0 || h <= 0 || w > 8192 || h > 8192) {
        STBI_FREE(rgba);
        return NULL;
    }
    size_t count = (size_t)(uint32_t)w * (size_t)(uint32_t)h;
    uint32_t *pixels = malloc(count * sizeof(uint32_t));
    if (pixels) {
        for (size_t i = 0; i < count; ++i) {
            pixels[i] = ((uint32_t)rgba[i * 4u + 3u] << 24u) |
                        ((uint32_t)rgba[i * 4u] << 16u) |
                        ((uint32_t)rgba[i * 4u + 1u] << 8u) |
                        (uint32_t)rgba[i * 4u + 2u];
        }
        *width = (uint32_t)w;
        *height = (uint32_t)h;
    }
    STBI_FREE(rgba);
    return pixels;
}
