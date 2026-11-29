/*
 * The preview pane, and what a Windows program is.
 *
 * The pane shows the one selected item: a folder's item count, the start
 * of a text file, a picture scaled to fit, or -- for a Windows program --
 * which CPU it was built for. That one matters here: a 32-bit program runs
 * through Wine's WoW64 (the i386-windows DLLs from libwine:i386), which is
 * slow and not complete, and the pane says so before anyone double-clicks
 * one and wonders why it takes so long.
 *
 * Content is loaded from on_tick when the selection changes, never during
 * a paint.
 */

#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>


#define TEXT_PREVIEW_MAX  (24u * 1024u)
#define IMAGE_FILE_MAX    (32u * 1024u * 1024u)
#define PE_SCAN_MAX       (768u * 1024u)
#define FOLDER_COUNT_MAX  10000u

/* ------------------------------------------------------------ helpers */

static uint8_t *read_head(const char *path, uint32_t max, uint32_t *len)
{
    int32_t fd = file_open(path, 0);
    if (fd < 0) return NULL;
    uint8_t *buf = malloc(max + 1u);
    uint32_t got = 0;
    while (buf && got < max) {
        int64_t n = file_read(fd, buf + got, max - got);
        if (n <= 0) break;
        got += (uint32_t)n;
    }
    file_close(fd);
    if (buf) buf[got] = 0;
    if (len) *len = got;
    return buf;
}

static uint16_t rd16(const uint8_t *p) { return (uint16_t)(p[0] | (p[1] << 8)); }
static uint32_t rd32(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8) | ((uint32_t)p[2] << 16) | ((uint32_t)p[3] << 24);
}

static bool mem_has(const uint8_t *hay, uint32_t n, const char *needle, uint32_t m)
{
    if (m == 0 || n < m) return false;
    for (uint32_t i = 0; i + m <= n; ++i)
        if (hay[i] == (uint8_t)needle[0] && memcmp(hay + i, needle, m) == 0) return true;
    return false;
}

bool fm_read_pe(const char *path, fm_pe_info_t *out)
{
    memset(out, 0, sizeof(*out));
    uint32_t len = 0;
    uint8_t *b = read_head(path, PE_SCAN_MAX, &len);
    if (!b) return false;
    bool ok = false;
    if (len >= 0x40 && b[0] == 'M' && b[1] == 'Z') {
        uint32_t pe = rd32(b + 0x3c);
        if (pe + 24u + 96u <= len && memcmp(b + pe, "PE\0\0", 4) == 0) {
            out->machine = rd16(b + pe + 4);
            const uint8_t *opt = b + pe + 24;
            uint16_t magic = rd16(opt);
            out->subsystem = rd16(opt + 68);
            uint32_t dd = magic == 0x20b ? 112u : 96u;          /* data directories */
            if (pe + 24u + dd + 15u * 8u <= len)
                out->dotnet = rd32(opt + dd + 14u * 8u) != 0;   /* CLR runtime header */
            ok = true;
        }
    }
    if (ok) {
        static const char nsis[] = "\xEF\xBE\xAD\xDENullsoftInst";
        if (mem_has(b, len, nsis, (uint32_t)sizeof(nsis) - 1u)) {
            out->installer = true;
            snprintf(out->installer_name, sizeof(out->installer_name), "NSIS");
        } else if (mem_has(b, len, "Inno Setup", 10u)) {
            out->installer = true;
            snprintf(out->installer_name, sizeof(out->installer_name), "Inno Setup");
        } else if (mem_has(b, len, "InstallShield", 13u)) {
            out->installer = true;
            snprintf(out->installer_name, sizeof(out->installer_name), "InstallShield");
        }
    }
    free(b);
    return ok;
}

const char *fm_pe_machine_label(uint16_t machine)
{
    switch (machine) {
    case 0x8664: return "x64 (64 ビット)";
    case 0x014c: return "x86 (32 ビット)";
    case 0xaa64: return "ARM64";
    case 0x01c4: return "ARM (32 ビット)";
    case 0x0200: return "Itanium";
    default:     return "不明な CPU";
    }
}

bool fm_is_elf(const char *path)
{
    uint32_t len = 0;
    uint8_t *b = read_head(path, 4u, &len);
    bool elf = b && len == 4 && b[0] == 0x7f && b[1] == 'E' && b[2] == 'L' && b[3] == 'F';
    free(b);
    return elf;
}

/* ------------------------------------------------------------ loading */

void fm_preview_clear(void)
{
    free(g.preview.text);
    free(g.preview.pixels);
    memset(&g.preview, 0, sizeof(g.preview));
}

static void load_text(const char *path)
{
    uint32_t len = 0;
    uint8_t *b = read_head(path, TEXT_PREVIEW_MAX, &len);
    if (!b) { snprintf(g.preview.error, sizeof(g.preview.error), "ファイルを読み取れません"); return; }
    /* binary data is not text, whatever its name */
    uint32_t nul = 0;
    for (uint32_t i = 0; i < len; ++i) if (b[i] == 0) ++nul;
    if (nul > 0) {
        free(b);
        g.preview.kind = PV_PLAIN;
        return;
    }
    /* tabs to spaces, CR dropped: the font has no glyph for either */
    char *t = malloc((size_t)len * 4u + 1u);
    uint32_t o = 0, col = 0;
    for (uint32_t i = 0; t && i < len; ++i) {
        uint8_t c = b[i];
        if (c == '\r') continue;
        if (c == '\t') { do { t[o++] = ' '; ++col; } while (col % 4u); continue; }
        if (c == '\n') col = 0; else if ((c & 0xC0u) != 0x80u) ++col;
        t[o++] = (char)c;
    }
    free(b);
    if (!t) return;
    t[o] = '\0';
    g.preview.text = t;
    g.preview.text_len = o;
    g.preview.text_truncated = len >= TEXT_PREVIEW_MAX;
    g.preview.kind = PV_TEXT;
}

static void load_image(const char *path)
{
    uint32_t len = 0;
    uint8_t *enc = read_head(path, IMAGE_FILE_MAX, &len);
    if (!enc || len == 0) {
        free(enc);
        snprintf(g.preview.error, sizeof(g.preview.error), "画像を読み取れません");
        g.preview.kind = PV_PLAIN;
        return;
    }
    int w = 0, h = 0;
    uint8_t *rgba = fm_image_decode(enc, len, &w, &h);
    free(enc);
    if (!rgba || w <= 0 || h <= 0) {
        fm_image_free(rgba);
        snprintf(g.preview.error, sizeof(g.preview.error), "この形式の画像はプレビューできません");
        g.preview.kind = PV_PLAIN;
        return;
    }
    int32_t box_w = FM_PREVIEW_W - 40, box_h = 240;
    int32_t pw = w, ph = h;
    if (pw > box_w) { ph = (int32_t)((int64_t)ph * box_w / pw); pw = box_w; }
    if (ph > box_h) { pw = (int32_t)((int64_t)pw * box_h / ph); ph = box_h; }
    if (pw < 1) pw = 1;
    if (ph < 1) ph = 1;
    uint32_t *px = malloc((size_t)pw * (size_t)ph * 4u);
    if (px) {
        /* box filter: each output pixel averages the source pixels under it */
        for (int32_t y = 0; y < ph; ++y) {
            int32_t sy0 = (int32_t)((int64_t)y * h / ph), sy1 = (int32_t)((int64_t)(y + 1) * h / ph);
            if (sy1 <= sy0) sy1 = sy0 + 1;
            for (int32_t x = 0; x < pw; ++x) {
                int32_t sx0 = (int32_t)((int64_t)x * w / pw), sx1 = (int32_t)((int64_t)(x + 1) * w / pw);
                if (sx1 <= sx0) sx1 = sx0 + 1;
                uint32_t r = 0, gg = 0, bb = 0, a = 0, cnt = 0;
                for (int32_t sy = sy0; sy < sy1 && sy < h; ++sy)
                    for (int32_t sx = sx0; sx < sx1 && sx < w; ++sx) {
                        const uint8_t *s = rgba + ((size_t)sy * (size_t)w + (size_t)sx) * 4u;
                        r += s[0]; gg += s[1]; bb += s[2]; a += s[3]; ++cnt;
                    }
                if (!cnt) cnt = 1;
                px[(size_t)y * (size_t)pw + (size_t)x] =
                    ((a / cnt) << 24) | ((r / cnt) << 16) | ((gg / cnt) << 8) | (bb / cnt);
            }
        }
    }
    fm_image_free(rgba);
    g.preview.pixels = px;
    g.preview.pw = pw;
    g.preview.ph = ph;
    g.preview.iw = w;
    g.preview.ih = h;
    g.preview.kind = px ? PV_IMAGE : PV_PLAIN;
}

static void load_folder(const char *path)
{
    g.preview.kind = PV_FOLDER;
    int32_t d = file_opendir(path);
    if (d < 0) { snprintf(g.preview.error, sizeof(g.preview.error), "フォルダーを開けません"); return; }
    file_dirent_t de;
    uint32_t n = 0;
    while (file_readdir(d, &de) > 0) {
        de.name[sizeof(de.name) - 1] = '\0';
        if (!de.name[0] || strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0) continue;
        if (++n >= FOLDER_COUNT_MAX) { g.preview.folder_more = true; break; }
    }
    file_closedir(d);
    g.preview.folder_items = n;
}

void fm_preview_update(void)
{
    if (!g.show_preview) {
        if (g.preview.kind != PV_NONE) fm_preview_clear();
        return;
    }
    uint64_t bytes = 0;
    uint32_t n = fm_selected_count(&bytes);
    char key[FM_PATH_MAX];
    fm_entry_t *e = n == 1 ? fm_single_selection() : NULL;
    if (n > 1) snprintf(key, sizeof(key), "\x01multi:%u:%llu", n, (unsigned long long)bytes);
    else if (e) fm_join(g.cwd, e->name, key, sizeof(key));
    else key[0] = '\0';
    /* a changed size is a changed file (a download finishing) */
    if (e) {
        size_t kl = strlen(key);
        snprintf(key + kl, sizeof(key) - kl, "\x01%u", e->size);
    }
    if (strcmp(key, g.preview.path) == 0) return;

    fm_preview_clear();
    snprintf(g.preview.path, sizeof(g.preview.path), "%s", key);
    if (n > 1) {
        g.preview.kind = PV_MULTI;
        g.preview.multi_count = n;
        g.preview.multi_bytes = bytes;
        return;
    }
    if (!e) return;
    char full[FM_PATH_MAX];
    fm_join(g.cwd, e->name, full, sizeof(full));
    g.preview.info_ok = file_get_info(full, &g.preview.info, 0) >= 0;
    switch ((fm_kind_t)e->kind) {
    case KIND_FOLDER:  load_folder(full); break;
    case KIND_TEXT:
    case KIND_DESKTOP: load_text(full); break;
    case KIND_IMAGE:   load_image(full); break;
    case KIND_WIN_EXE:
        g.preview.kind = fm_read_pe(full, &g.preview.pe) ? PV_PROGRAM : PV_PLAIN;
        break;
    default:
        /* a name with no extension may still be text (README, LICENSE) */
        if (!strchr(e->name, '.') && e->size < 4u * 1024u * 1024u && !fm_is_elf(full)) load_text(full);
        else g.preview.kind = PV_PLAIN;
        break;
    }
}
