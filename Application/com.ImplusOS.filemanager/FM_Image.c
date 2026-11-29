/*
 * Picture decoding for the preview pane: stb_image, built here alone with
 * its warnings off for the whole file (several of the ones it trips are
 * reported at the end of the translation unit, past any pragma pop).
 */

#include "FM.h"

#include <stdlib.h>
#include <string.h>

#pragma GCC diagnostic ignored "-Wconversion"
#pragma GCC diagnostic ignored "-Wsign-conversion"
#pragma GCC diagnostic ignored "-Wunused-function"
#pragma GCC diagnostic ignored "-Wshadow"
#pragma GCC diagnostic ignored "-Wtype-limits"
#pragma GCC diagnostic ignored "-Wimplicit-fallthrough"

static void *fm_realloc_sized(void *p, size_t old_size, size_t new_size)
{
    if (new_size == 0) { free(p); return NULL; }
    void *q = malloc(new_size);
    if (q && p) memcpy(q, p, old_size < new_size ? old_size : new_size);
    if (q) free(p);
    return q;
}

#define STB_IMAGE_IMPLEMENTATION
#define STB_IMAGE_STATIC
#define STBI_NO_STDIO
#define STBI_NO_SIMD
#define STBI_NO_THREAD_LOCALS
#define STBI_NO_HDR
#define STBI_NO_LINEAR
#define STBI_ONLY_PNG
#define STBI_ONLY_JPEG
#define STBI_ONLY_BMP
#define STBI_ONLY_GIF
#define STBI_ONLY_TGA
#define STBI_MALLOC(z)              malloc(z)
#define STBI_REALLOC(p, z)          fm_realloc_sized(p, 0, z)
#define STBI_REALLOC_SIZED(p, o, z) fm_realloc_sized(p, o, z)
#define STBI_FREE(p)                free(p)
#define STBI_ASSERT(x)              ((void)0)
#include "Header/stb_image.h"

uint8_t *fm_image_decode(const uint8_t *data, uint32_t len, int *w, int *h)
{
    int n = 0;
    return stbi_load_from_memory(data, (int)len, w, h, &n, 4);
}

void fm_image_free(uint8_t *pixels)
{
    if (pixels) stbi_image_free(pixels);
}
