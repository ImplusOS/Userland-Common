#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "Settings.h"
#include "TimeZone.h"

#define RECORD_SUFFIX  ".trashinfo"
#define RECORD_MAX     4096u
#define TRY_MAX        1000u

static char g_base[FM_PATH_MAX];
static char g_files[FM_PATH_MAX];
static char g_records[FM_PATH_MAX];

void fm_trash_init(const char *home)
{
    fm_join(home, ".local/share/Trash", g_base, sizeof(g_base));
    fm_join(g_base, "files", g_files, sizeof(g_files));
    fm_join(g_base, "info", g_records, sizeof(g_records));
}

const char *fm_trash_folder(void) { return g_files; }
const char *fm_trash_records(void) { return g_records; }
bool fm_in_trash(void) { return fm_is_inside(g.cwd, g_files); }

bool fm_is_trashed(const char *path)
{
    const size_t n = strlen(g_files);
    return strncmp(path, g_files, n) == 0 && path[n] == '/' && path[n + 1] != '\0' &&
           strchr(path + n + 1, '/') == NULL;
}

bool fm_make_folders(const char *path)
{
    char part[FM_PATH_MAX];
    snprintf(part, sizeof(part), "%s", path);
    for (char *p = part + 1;; ++p) {
        if (*p != '/' && *p != '\0') continue;
        const char keep = *p;
        bool is_dir = false;
        *p = '\0';
        if (fm_path_exists(part, &is_dir) ? !is_dir : file_mkdir(part) < 0) return false;
        if (keep == '\0') return true;
        *p = keep;
    }
}

bool fm_trash_prepare(void)
{
    return fm_make_folders(g_files) && fm_make_folders(g_records);
}

static void record_path(const char *trashed, char *out, size_t cap)
{
    snprintf(out, cap, "%s/%s" RECORD_SUFFIX, g_records, fm_basename(trashed));
}

static void put_escaped(char *out, size_t cap, const char *path)
{
    static const char hex[] = "0123456789ABCDEF";
    size_t o = 0;
    for (const unsigned char *p = (const unsigned char *)path; *p && o + 4 < cap; ++p) {
        const bool plain = (*p >= '0' && *p <= '9') || (*p >= 'A' && *p <= 'Z') ||
                           (*p >= 'a' && *p <= 'z') || strchr("/-_.~", *p) != NULL;
        if (plain) {
            out[o++] = (char)*p;
        } else {
            out[o++] = '%';
            out[o++] = hex[*p >> 4];
            out[o++] = hex[*p & 15];
        }
    }
    out[o] = '\0';
}

static int hex_value(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    return -1;
}

static bool take_escaped(const char *from, char *out, size_t cap)
{
    size_t o = 0;
    while (*from && *from != '\n' && *from != '\r') {
        int value = (unsigned char)*from++;
        if (value == '%') {
            const int high = hex_value(from[0]);
            const int low = high < 0 ? -1 : hex_value(from[1]);
            if (low < 0) return false;
            value = high * 16 + low;
            from += 2;
        }
        if (value == 0 || o + 1 >= cap) return false;
        out[o++] = (char)value;
    }
    out[o] = '\0';
    return out[0] == '/';
}

static bool write_record(const char *record, const char *path)
{
    char escaped[FM_PATH_MAX * 3];
    char text[FM_PATH_MAX * 3 + 96];
    char when[32] = "1970-01-01T00:00:00";
    desktop_settings_t settings;
    struct timespec now;
    struct tm t;
    (void)settings_load(&settings);
    if (clock_gettime(CLOCK_REALTIME, &now) == 0 &&
        timezone_local(settings_timezone_rule(&settings), now.tv_sec, &t)) {
        snprintf(when, sizeof(when), "%04d-%02d-%02dT%02d:%02d:%02d", t.tm_year + 1900,
                 t.tm_mon + 1, t.tm_mday, t.tm_hour, t.tm_min, t.tm_sec);
    }
    put_escaped(escaped, sizeof(escaped), path);
    const int size = snprintf(text, sizeof(text), "[Trash Info]\nPath=%s\nDeletionDate=%s\n",
                              escaped, when);
    const int32_t fd = file_creat(record);
    if (fd < 0) return false;
    const bool good = file_write(fd, text, (uint64_t)size) == size;
    file_close(fd);
    if (!good) (void)file_unlink(record);
    return good;
}

bool fm_trash_reserve(const char *path, char *out, size_t cap)
{
    char stem[FM_NAME_MAX], ext[FM_NAME_MAX] = "";
    snprintf(stem, sizeof(stem), "%s", fm_basename(path));
    char *dot = strrchr(stem, '.');
    if (dot && dot != stem) {
        snprintf(ext, sizeof(ext), "%s", dot);
        *dot = '\0';
    }
    for (uint32_t i = 1; i < TRY_MAX; ++i) {
        char name[FM_NAME_MAX * 2 + 16], record[FM_PATH_MAX];
        if (i == 1) snprintf(name, sizeof(name), "%s%s", stem, ext);
        else snprintf(name, sizeof(name), "%s.%u%s", stem, i, ext);
        if (strlen(name) + sizeof(RECORD_SUFFIX) > FM_LEAF_MAX ||
            strlen(g_records) + strlen(name) + sizeof(RECORD_SUFFIX) >= cap) return false;
        fm_join(g_files, name, out, cap);
        record_path(out, record, sizeof(record));
        if (fm_path_exists(out, NULL) || fm_path_exists(record, NULL)) continue;
        return write_record(record, path);
    }
    return false;
}

bool fm_trash_origin(const char *trashed, char *out, size_t cap)
{
    char record[FM_PATH_MAX], text[RECORD_MAX + 1u];
    record_path(trashed, record, sizeof(record));
    const int32_t fd = file_open(record, 0);
    if (fd < 0) return false;
    const int64_t n = file_read(fd, text, RECORD_MAX);
    file_close(fd);
    if (n <= 0) return false;
    text[n] = '\0';
    const char *path = strstr(text, "\nPath=");
    return path != NULL && take_escaped(path + 6, out, cap);
}

void fm_trash_forget(const char *trashed)
{
    char record[FM_PATH_MAX];
    record_path(trashed, record, sizeof(record));
    (void)file_unlink(record);
}
