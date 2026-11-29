/*
 * The folder on screen: what is in it, what each thing is, and the order
 * and filter it is shown in.
 *
 * A listing is one pass of readdir, which already says for every entry
 * whether it is a folder and how big it is, plus one file_get_info() per
 * entry for its modification time and whether it is a symlink. file_stat()
 * is not used per entry: on the boot media a stat makes the filesystem
 * look the node up as an open file, and that lookup allocates.
 */

#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

/* ------------------------------------------------------------ paths */

void fm_join(const char *dir, const char *name, char *out, size_t cap)
{
    size_t n = strlen(dir);
    if (n > 0 && dir[n - 1] == '/') snprintf(out, cap, "%s%s", dir, name);
    else snprintf(out, cap, "%s/%s", dir, name);
}

void fm_parent(const char *path, char *out, size_t cap)
{
    snprintf(out, cap, "%s", path);
    char *slash = strrchr(out, '/');
    if (slash == NULL || slash == out) snprintf(out, cap, "/");
    else *slash = '\0';
}

const char *fm_basename(const char *path)
{
    const char *slash = strrchr(path, '/');
    if (slash == NULL) return path;
    return slash[1] ? slash + 1 : path;
}

/* Absolute, no "//", no "." or "..", no trailing slash (except "/"). */
void fm_clean_path(const char *in, char *out, size_t cap)
{
    char tmp[FM_PATH_MAX];
    if (in == NULL || in[0] == '\0') in = "/";
    if (in[0] != '/') snprintf(tmp, sizeof(tmp), "/%s", in);
    else snprintf(tmp, sizeof(tmp), "%s", in);

    size_t o = 0;
    out[o] = '\0';
    const char *p = tmp;
    while (*p) {
        while (*p == '/') ++p;
        if (!*p) break;
        const char *seg = p;
        while (*p && *p != '/') ++p;
        size_t len = (size_t)(p - seg);
        if (len == 1 && seg[0] == '.') continue;
        if (len == 2 && seg[0] == '.' && seg[1] == '.') {
            while (o > 0 && out[o - 1] != '/') --o;
            if (o > 0) --o;
            out[o] = '\0';
            continue;
        }
        if (o + 1 + len + 1 > cap) break;
        out[o++] = '/';
        memcpy(out + o, seg, len);
        o += len;
        out[o] = '\0';
    }
    if (o == 0) snprintf(out, cap, "/");
}

/* path == dir, or path is somewhere below it. */
bool fm_is_inside(const char *path, const char *dir)
{
    size_t n = strlen(dir);
    if (strcmp(dir, "/") == 0) return true;
    return strncmp(path, dir, n) == 0 && (path[n] == '\0' || path[n] == '/');
}

bool fm_path_exists(const char *path, bool *is_dir)
{
    file_stat_t st;
    if (file_stat(path, &st) < 0 || !st.exists) return false;
    if (is_dir) *is_dir = st.is_dir != 0;
    return true;
}

/* ------------------------------------------------------------ kinds */

bool fm_ends_with_ci(const char *text, const char *suffix)
{
    size_t n = strlen(text), m = strlen(suffix);
    if (n < m) return false;
    return strcasecmp(text + n - m, suffix) == 0;
}

typedef struct { const char *ext; fm_kind_t kind; const char *label; } ext_info_t;

/* The text group is kept in step with XdgOpen's list (XdgOpen/Main.c): a
 * download offered as text has to be text whichever way it gets opened. */
static const ext_info_t k_ext[] = {
    { ".txt",  KIND_TEXT, "テキスト ドキュメント" },
    { ".md",   KIND_TEXT, "Markdown ドキュメント" },
    { ".log",  KIND_TEXT, "テキスト ドキュメント (ログ)" },
    { ".c",    KIND_TEXT, "C ソース ファイル" },
    { ".h",    KIND_TEXT, "C ヘッダー ファイル" },
    { ".cpp",  KIND_TEXT, "C++ ソース ファイル" },
    { ".cc",   KIND_TEXT, "C++ ソース ファイル" },
    { ".hpp",  KIND_TEXT, "C++ ヘッダー ファイル" },
    { ".py",   KIND_TEXT, "Python ファイル" },
    { ".sh",   KIND_TEXT, "シェル スクリプト" },
    { ".js",   KIND_TEXT, "JavaScript ファイル" },
    { ".json", KIND_TEXT, "JSON ファイル" },
    { ".xml",  KIND_TEXT, "XML ドキュメント" },
    { ".html", KIND_TEXT, "HTML ドキュメント" },
    { ".htm",  KIND_TEXT, "HTML ドキュメント" },
    { ".css",  KIND_TEXT, "CSS ファイル" },
    { ".csv",  KIND_TEXT, "CSV ファイル" },
    { ".ini",  KIND_TEXT, "構成設定" },
    { ".cfg",  KIND_TEXT, "構成設定" },
    { ".conf", KIND_TEXT, "構成設定" },
    { ".yml",  KIND_TEXT, "YAML ファイル" },
    { ".yaml", KIND_TEXT, "YAML ファイル" },
    { ".list", KIND_TEXT, "テキスト ドキュメント" },
    { ".theme",KIND_TEXT, "テーマ ファイル" },
    { ".patch",KIND_TEXT, "パッチ ファイル" },
    { ".reg",  KIND_TEXT, "レジストリ エントリ" },
    { ".env",  KIND_TEXT, "環境設定ファイル" },
    { ".desktop", KIND_DESKTOP, "デスクトップ エントリ" },
    { ".png",  KIND_IMAGE, "PNG ファイル" },
    { ".jpg",  KIND_IMAGE, "JPEG ファイル" },
    { ".jpeg", KIND_IMAGE, "JPEG ファイル" },
    { ".bmp",  KIND_IMAGE, "ビットマップ イメージ" },
    { ".gif",  KIND_IMAGE, "GIF ファイル" },
    { ".tga",  KIND_IMAGE, "TGA ファイル" },
    { ".ico",  KIND_IMAGE, "アイコン" },
    { ".svg",  KIND_IMAGE, "SVG ドキュメント" },
    { ".webp", KIND_IMAGE, "WebP ファイル" },
    { ".exe",  KIND_WIN_EXE, "アプリケーション" },
    { ".com",  KIND_WIN_EXE, "MS-DOS アプリケーション" },
    { ".scr",  KIND_WIN_EXE, "スクリーン セーバー" },
    { ".msi",  KIND_WIN_MSI, "Windows インストーラー パッケージ" },
    { ".bat",  KIND_WIN_BATCH, "Windows バッチ ファイル" },
    { ".cmd",  KIND_WIN_BATCH, "Windows コマンド スクリプト" },
    { ".dll",  KIND_FILE, "アプリケーション拡張" },
    { ".sys",  KIND_FILE, "システム ファイル" },
    { ".lnk",  KIND_FILE, "ショートカット" },
    { ".ELF",  KIND_NATIVE_APP, "ImplusOS アプリケーション" },
    { ".so",   KIND_FILE, "共有ライブラリ" },
    { ".zip",  KIND_ARCHIVE, "圧縮 (zip 形式) フォルダー" },
    { ".7z",   KIND_ARCHIVE, "7Z ファイル" },
    { ".rar",  KIND_ARCHIVE, "RAR ファイル" },
    { ".tar",  KIND_ARCHIVE, "TAR アーカイブ" },
    { ".gz",   KIND_ARCHIVE, "GZ 圧縮ファイル" },
    { ".xz",   KIND_ARCHIVE, "XZ 圧縮ファイル" },
    { ".bz2",  KIND_ARCHIVE, "BZ2 圧縮ファイル" },
    { ".zst",  KIND_ARCHIVE, "Zstandard 圧縮ファイル" },
    { ".deb",  KIND_ARCHIVE, "Debian パッケージ" },
    { ".iso",  KIND_ARCHIVE, "ディスク イメージ ファイル" },
    { ".img",  KIND_ARCHIVE, "ディスク イメージ ファイル" },
    { ".cab",  KIND_ARCHIVE, "キャビネット ファイル" },
    { ".mp3",  KIND_AUDIO, "MP3 形式サウンド" },
    { ".wav",  KIND_AUDIO, "WAV 形式サウンド" },
    { ".ogg",  KIND_AUDIO, "OGG 形式サウンド" },
    { ".flac", KIND_AUDIO, "FLAC 形式サウンド" },
    { ".mp4",  KIND_VIDEO, "MP4 ビデオ" },
    { ".webm", KIND_VIDEO, "WebM ビデオ" },
    { ".mkv",  KIND_VIDEO, "MKV ビデオ" },
    { ".pdf",  KIND_DOCUMENT, "PDF ドキュメント" },
    { ".doc",  KIND_DOCUMENT, "Word 97-2003 文書" },
    { ".docx", KIND_DOCUMENT, "Word 文書" },
    { ".xls",  KIND_DOCUMENT, "Excel 97-2003 ワークシート" },
    { ".xlsx", KIND_DOCUMENT, "Excel ワークシート" },
    { ".ppt",  KIND_DOCUMENT, "PowerPoint 97-2003 プレゼンテーション" },
    { ".pptx", KIND_DOCUMENT, "PowerPoint プレゼンテーション" },
    { ".ttf",  KIND_FILE, "TrueType フォント ファイル" },
    { ".otf",  KIND_FILE, "OpenType フォント ファイル" },
    { ".crdownload", KIND_FILE, "ダウンロード中のファイル" },
    { ".part", KIND_FILE, "ダウンロード中のファイル" },
};

static const ext_info_t *ext_lookup(const char *name)
{
    const char *dot = strrchr(name, '.');
    if (dot == NULL || dot == name) return NULL;
    for (size_t i = 0; i < sizeof(k_ext) / sizeof(k_ext[0]); ++i) {
        /* ".ELF" is ImplusOS's own naming and case-sensitive on purpose:
         * a Linux "prog.elf" is not a native program. */
        if (strcmp(k_ext[i].ext, ".ELF") == 0) {
            if (strcmp(dot, ".ELF") == 0) return &k_ext[i];
            continue;
        }
        if (strcasecmp(dot, k_ext[i].ext) == 0) return &k_ext[i];
    }
    return NULL;
}

fm_kind_t fm_kind_of(const char *name, bool is_dir)
{
    if (is_dir) return KIND_FOLDER;
    const ext_info_t *x = ext_lookup(name);
    return x ? x->kind : KIND_FILE;
}

/* Windows' "種類" column: the registered name of the type, or "XYZ ファイル"
 * for an extension nobody registered, or just "ファイル". */
const char *fm_kind_label(const fm_entry_t *e, char *buf, size_t cap)
{
    if (e->is_dir) return e->is_link ? "ファイル フォルダー (リンク)" : "ファイル フォルダー";
    const ext_info_t *x = ext_lookup(e->name);
    if (x) {
        if (e->is_link) {
            snprintf(buf, cap, "%s (リンク)", x->label);
            return buf;
        }
        return x->label;
    }
    const char *dot = strrchr(e->name, '.');
    if (dot && dot != e->name && dot[1] && strlen(dot) <= 12) {
        size_t o = 0;
        for (const char *p = dot + 1; *p && o + 1 < cap; ++p) {
            char ch = *p;
            if (ch >= 'a' && ch <= 'z') ch = (char)(ch - 32);
            buf[o++] = ch;
        }
        buf[o] = '\0';
        size_t n = strlen(buf);
        snprintf(buf + n, cap - n, " ファイル");
        return buf;
    }
    return e->is_link ? "ショートカット" : "ファイル";
}

ui_icon_t fm_kind_icon(fm_kind_t kind)
{
    switch (kind) {
    case KIND_FOLDER:     return UI_ICON_FOLDER;
    case KIND_TEXT:       return UI_ICON_FILE;
    case KIND_DESKTOP:    return UI_ICON_OPEN_EXTERNAL;
    case KIND_IMAGE:      return UI_ICON_IMAGE;
    case KIND_WIN_EXE:
    case KIND_WIN_MSI:    return UI_ICON_PROGRAM;
    case KIND_WIN_BATCH:  return UI_ICON_TERMINAL;
    case KIND_NATIVE_APP: return UI_ICON_APPS;
    case KIND_ARCHIVE:    return UI_ICON_ARCHIVE;
    case KIND_AUDIO:
    case KIND_VIDEO:
    case KIND_DOCUMENT:
    case KIND_FILE:
    default:              return UI_ICON_FILE;
    }
}

/* Folders in Windows 11's folder yellow; types that do something when
 * opened in a colour of their own; everything else in the text colour. */
uint32_t fm_kind_color(fm_kind_t kind)
{
    switch (kind) {
    case KIND_FOLDER:     return 0xFFE8B23Fu;
    case KIND_IMAGE:      return 0xFF3FA66Bu;
    case KIND_WIN_EXE:
    case KIND_WIN_MSI:    return 0xFF2F7DD1u;
    case KIND_WIN_BATCH:  return 0xFF5B6B7Cu;
    case KIND_NATIVE_APP: return 0xFF7A5BC7u;
    case KIND_ARCHIVE:    return 0xFFC98A1Au;
    case KIND_DESKTOP:    return 0xFF2F7DD1u;
    default:              return fm_theme()->text_dim;
    }
}

/* ------------------------------------------------------------ format */

void fm_format_size(uint64_t bytes, char *out, size_t cap)
{
    /* Windows' details view: whole KB, rounded up, with digit grouping. */
    uint64_t kb = (bytes + 1023u) / 1024u;
    if (bytes == 0) { snprintf(out, cap, "0 KB"); return; }
    char digits[32];
    snprintf(digits, sizeof(digits), "%llu", (unsigned long long)kb);
    size_t n = strlen(digits), o = 0;
    for (size_t i = 0; i < n && o + 2 < cap; ++i) {
        if (i > 0 && (n - i) % 3 == 0) out[o++] = ',';
        out[o++] = digits[i];
    }
    out[o] = '\0';
    snprintf(out + o, cap - o, " KB");
}

/* "2.27 MB (2,380,800 バイト)" as the properties dialog shows it. */
void fm_format_size_exact(uint64_t bytes, char *out, size_t cap)
{
    char human[32];
    if (bytes < 1024u) snprintf(human, sizeof(human), "%llu バイト", (unsigned long long)bytes);
    else if (bytes < 1024u * 1024u)
        snprintf(human, sizeof(human), "%llu.%02llu KB", (unsigned long long)(bytes / 1024u),
                 (unsigned long long)((bytes % 1024u) * 100u / 1024u));
    else if (bytes < 1024ull * 1024u * 1024u)
        snprintf(human, sizeof(human), "%llu.%02llu MB", (unsigned long long)(bytes / (1024u * 1024u)),
                 (unsigned long long)((bytes % (1024u * 1024u)) * 100u / (1024u * 1024u)));
    else
        snprintf(human, sizeof(human), "%llu.%02llu GB",
                 (unsigned long long)(bytes / (1024ull * 1024u * 1024u)),
                 (unsigned long long)((bytes % (1024ull * 1024u * 1024u)) * 100u /
                                      (1024ull * 1024u * 1024u)));
    char digits[32], grouped[40];
    snprintf(digits, sizeof(digits), "%llu", (unsigned long long)bytes);
    size_t n = strlen(digits), o = 0;
    for (size_t i = 0; i < n && o + 2 < sizeof(grouped); ++i) {
        if (i > 0 && (n - i) % 3 == 0) grouped[o++] = ',';
        grouped[o++] = digits[i];
    }
    grouped[o] = '\0';
    if (bytes < 1024u) snprintf(out, cap, "%s", human);
    else snprintf(out, cap, "%s (%s バイト)", human, grouped);
}

/* The system clock is UTC (/etc/localtime is Etc/UTC, and the taskbar
 * clock shows UTC), so times are shown in UTC too, in the same
 * "YYYY/MM/DD HH:MM" shape as the clock. */
void fm_format_time(int64_t sec, char *out, size_t cap)
{
    if (sec <= 0) { snprintf(out, cap, "-"); return; }
    time_t t = (time_t)sec;
    struct tm r;
    if (!gmtime_r(&t, &r)) { snprintf(out, cap, "-"); return; }
    snprintf(out, cap, "%04d/%02d/%02d %02d:%02d", r.tm_year + 1900, r.tm_mon + 1,
             r.tm_mday, r.tm_hour, r.tm_min);
}

/* ------------------------------------------------------------ listing */

static bool reserve_entries(uint32_t want)
{
    if (want <= g.entry_cap) return true;
    uint32_t cap = g.entry_cap ? g.entry_cap * 2u : 256u;
    while (cap < want) cap *= 2u;
    fm_entry_t *e = realloc(g.entries, (size_t)cap * sizeof(*e));
    if (!e) return false;
    g.entries = e;
    g.entry_cap = cap;
    return true;
}

static bool reserve_view(uint32_t want)
{
    if (want <= g.view_cap) return true;
    uint32_t cap = g.view_cap ? g.view_cap * 2u : 256u;
    while (cap < want) cap *= 2u;
    uint32_t *v = realloc(g.view, (size_t)cap * sizeof(*v));
    if (!v) return false;
    g.view = v;
    g.view_cap = cap;
    return true;
}

static uint64_t hash_step(uint64_t h, const void *p, size_t n)
{
    const uint8_t *b = p;
    for (size_t i = 0; i < n; ++i) { h ^= b[i]; h *= 1099511628211ull; }
    return h;
}

/* One readdir pass into `out` (not into g.entries, so a failed or
 * unchanged re-listing leaves the screen alone). */
typedef struct { fm_entry_t *e; uint32_t n, cap; uint64_t hash; } listing_t;

static bool read_listing(const char *path, listing_t *l)
{
    l->e = NULL; l->n = 0; l->cap = 0; l->hash = 1469598103934665603ull;
    int32_t d = file_opendir(path);
    if (d < 0) return false;
    file_dirent_t de;
    while (file_readdir(d, &de) > 0) {
        de.name[sizeof(de.name) - 1] = '\0';
        if (de.name[0] == '\0' || strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0)
            continue;
        if (l->n == l->cap) {
            uint32_t cap = l->cap ? l->cap * 2u : 128u;
            fm_entry_t *ne = realloc(l->e, (size_t)cap * sizeof(*ne));
            if (!ne) break;
            l->e = ne;
            l->cap = cap;
        }
        fm_entry_t *e = &l->e[l->n++];
        memset(e, 0, sizeof(*e));
        snprintf(e->name, sizeof(e->name), "%s", de.name);
        e->is_dir = de.is_dir ? 1u : 0u;
        e->size = e->is_dir ? 0u : de.size;
        e->hidden = de.name[0] == '.';
        e->kind = (uint8_t)fm_kind_of(e->name, e->is_dir);
        l->hash = hash_step(l->hash, e->name, strlen(e->name) + 1);
        l->hash = hash_step(l->hash, &e->size, sizeof(e->size));
        l->hash = hash_step(l->hash, &e->is_dir, 1);
    }
    file_closedir(d);
    return true;
}

static void fill_info(const char *dir, fm_entry_t *e)
{
    char full[FM_PATH_MAX];
    fm_join(dir, e->name, full, sizeof(full));
    file_info_t info;
    if (file_get_info(full, &info, 0) >= 0) {
        e->mtime = (info.flags & FILE_INFO_TIMES_REAL) ? info.mtime_sec : 0;
        e->is_link = (info.flags & FILE_INFO_SYMLINK) ? 1u : 0u;
    }
    e->info_ok = 1u;
}

/* Install a fresh listing, keeping the selection (by name) and the times
 * already read for entries that did not change. */
static void adopt_listing(const char *path, listing_t *l, bool same_folder)
{
    for (uint32_t i = 0; i < l->n; ++i) {
        fm_entry_t *e = &l->e[i];
        if (same_folder) {
            for (uint32_t j = 0; j < g.entry_count; ++j) {
                fm_entry_t *o = &g.entries[j];
                if (strcmp(o->name, e->name) != 0) continue;
                e->selected = o->selected;
                if (o->info_ok && o->size == e->size && o->is_dir == e->is_dir) {
                    e->mtime = o->mtime;
                    e->is_link = o->is_link;
                    e->info_ok = 1u;
                }
                break;
            }
        }
        if (!e->info_ok) fill_info(path, e);
    }
    if (reserve_entries(l->n ? l->n : 1u)) {
        if (l->n) memcpy(g.entries, l->e, (size_t)l->n * sizeof(*l->e));
        g.entry_count = l->n;
    }
    free(l->e);
    g.listing_hash = l->hash;
}

bool fm_load(const char *path)
{
    listing_t l;
    bool same = strcmp(path, g.cwd) == 0;
    char focus_name[FM_NAME_MAX] = "";
    fm_entry_t *fe = fm_view_entry(g.focus_index);
    if (same && fe) snprintf(focus_name, sizeof(focus_name), "%s", fe->name);

    if (!read_listing(path, &l)) {
        free(l.e);
        return false;
    }
    if (!same) {
        g.entry_count = 0;
        g.scroll = 0;
        g.focus_index = -1;
        g.anchor_index = -1;
    }
    snprintf(g.cwd, sizeof(g.cwd), "%s", path);
    adopt_listing(path, &l, same);
    g.cwd_ok = true;
    file_info_t info;
    g.cwd_writable = file_get_info(path, &info, FILE_INFO_WANT_WRITABLE) >= 0 &&
                     (info.flags & FILE_INFO_WRITABLE) != 0;
    fm_rebuild_view();
    g.focus_index = focus_name[0] ? fm_find_view_index(focus_name) : -1;
    fm_clamp_scroll();
    return true;
}

/* Re-read the current folder; returns true when what is shown changed. */
bool fm_relist(bool force)
{
    if (force) return fm_load(g.cwd);
    listing_t l;
    if (!read_listing(g.cwd, &l)) { free(l.e); return false; }
    if (l.hash == g.listing_hash) { free(l.e); return false; }
    char focus_name[FM_NAME_MAX] = "";
    fm_entry_t *fe = fm_view_entry(g.focus_index);
    if (fe) snprintf(focus_name, sizeof(focus_name), "%s", fe->name);
    adopt_listing(g.cwd, &l, true);
    fm_rebuild_view();
    g.focus_index = focus_name[0] ? fm_find_view_index(focus_name) : -1;
    fm_clamp_scroll();
    return true;
}

/* ------------------------------------------------------------ view */

static bool contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    if (n == 0) return true;
    for (const char *p = hay; *p; ++p)
        if (strncasecmp(p, needle, n) == 0) return true;
    return false;
}

/* Explorer's order: digit runs compare by value ("file2" < "file10"),
 * letters without regard to case. */
static int natural_cmp(const char *a, const char *b)
{
    while (*a && *b) {
        if (*a >= '0' && *a <= '9' && *b >= '0' && *b <= '9') {
            const char *za = a, *zb = b;
            while (*za == '0') ++za;
            while (*zb == '0') ++zb;
            const char *ea = za, *eb = zb;
            while (*ea >= '0' && *ea <= '9') ++ea;
            while (*eb >= '0' && *eb <= '9') ++eb;
            if (ea - za != eb - zb) return (ea - za) < (eb - zb) ? -1 : 1;
            for (; za < ea; ++za, ++zb)
                if (*za != *zb) return *za < *zb ? -1 : 1;
            a = ea; b = eb;
            continue;
        }
        char ca = *a, cb = *b;
        if (ca >= 'A' && ca <= 'Z') ca = (char)(ca + 32);
        if (cb >= 'A' && cb <= 'Z') cb = (char)(cb + 32);
        if (ca != cb) return (unsigned char)ca < (unsigned char)cb ? -1 : 1;
        ++a; ++b;
    }
    return *a ? 1 : (*b ? -1 : 0);
}

static int view_cmp(const void *pa, const void *pb)
{
    const fm_entry_t *a = &g.entries[*(const uint32_t *)pa];
    const fm_entry_t *b = &g.entries[*(const uint32_t *)pb];
    /* folders first whatever the order, as in Explorer */
    if (a->is_dir != b->is_dir) return a->is_dir ? -1 : 1;
    int r = 0;
    char ka[64], kb[64];
    switch (g.sort) {
    case SORT_MTIME:
        r = a->mtime < b->mtime ? -1 : (a->mtime > b->mtime ? 1 : 0);
        break;
    case SORT_SIZE:
        r = a->size < b->size ? -1 : (a->size > b->size ? 1 : 0);
        break;
    case SORT_KIND:
        r = strcmp(fm_kind_label(a, ka, sizeof(ka)), fm_kind_label(b, kb, sizeof(kb)));
        break;
    default:
        break;
    }
    if (g.sort_desc) r = -r;
    if (r == 0) {
        r = natural_cmp(a->name, b->name);
        if (g.sort == SORT_NAME && g.sort_desc) r = -r;
    }
    return r;
}

void fm_rebuild_view(void)
{
    g.view_count = 0;
    if (!reserve_view(g.entry_count ? g.entry_count : 1u)) return;
    const char *q = g.search.buf;
    for (uint32_t i = 0; i < g.entry_count; ++i) {
        fm_entry_t *e = &g.entries[i];
        e->shown = 0u;
        if (e->hidden && !g.show_hidden && !q[0]) { e->selected = 0u; continue; }
        if (q[0] && !contains_ci(e->name, q)) { e->selected = 0u; continue; }
        e->shown = 1u;
        g.view[g.view_count++] = i;
    }
    qsort(g.view, g.view_count, sizeof(g.view[0]), view_cmp);
    if (g.focus_index >= (int32_t)g.view_count) g.focus_index = (int32_t)g.view_count - 1;
}

fm_entry_t *fm_view_entry(int32_t view_index)
{
    if (view_index < 0 || (uint32_t)view_index >= g.view_count) return NULL;
    return &g.entries[g.view[view_index]];
}

int32_t fm_find_view_index(const char *name)
{
    for (uint32_t v = 0; v < g.view_count; ++v)
        if (strcmp(g.entries[g.view[v]].name, name) == 0) return (int32_t)v;
    return -1;
}

uint32_t fm_selected_count(uint64_t *bytes)
{
    uint32_t n = 0;
    uint64_t b = 0;
    for (uint32_t v = 0; v < g.view_count; ++v) {
        const fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        ++n;
        if (!e->is_dir) b += e->size;
    }
    if (bytes) *bytes = b;
    return n;
}

fm_entry_t *fm_single_selection(void)
{
    fm_entry_t *only = NULL;
    for (uint32_t v = 0; v < g.view_count; ++v) {
        fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        if (only) return NULL;
        only = e;
    }
    return only;
}

void fm_select_all(bool on)
{
    for (uint32_t i = 0; i < g.entry_count; ++i) g.entries[i].selected = 0u;
    if (on)
        for (uint32_t v = 0; v < g.view_count; ++v) g.entries[g.view[v]].selected = 1u;
}

void fm_select_only(int32_t view_index)
{
    fm_select_all(false);
    fm_entry_t *e = fm_view_entry(view_index);
    if (e) e->selected = 1u;
    g.focus_index = view_index;
    g.anchor_index = view_index;
    g.ensure_visible = true;
}

void fm_select_range(int32_t from, int32_t to, bool add)
{
    if (!add) fm_select_all(false);
    if (from > to) { int32_t t = from; from = to; to = t; }
    for (int32_t v = from; v <= to; ++v) {
        fm_entry_t *e = fm_view_entry(v);
        if (e) e->selected = 1u;
    }
}

/* Rows the current view has: one per entry in details, one per row of
 * tiles in the icon view. */
int32_t fm_rows_total(void)
{
    if (g.view_mode == VIEW_ICONS) {
        int32_t per = g.tiles_per_row > 0 ? g.tiles_per_row : 1;
        return ((int32_t)g.view_count + per - 1) / per;
    }
    return (int32_t)g.view_count;
}

void fm_clamp_scroll(void)
{
    int32_t rows = fm_rows_total();
    int32_t vis = g.visible_rows > 0 ? g.visible_rows : 1;
    int32_t max = rows - vis;
    if (max < 0) max = 0;
    if (g.scroll > max) g.scroll = max;
    if (g.scroll < 0) g.scroll = 0;
}
