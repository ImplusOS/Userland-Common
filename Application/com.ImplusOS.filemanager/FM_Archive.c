#include "Language.h"
#include "FM_Archive.h"
#include "FM_Download.h"

#include "Deflate.h"
#include "File.h"
#include "Process.h"
#include "Settings.h"
#include "TimeZone.h"
#include "Unicode/CP932/CP932.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#define LOCAL_SIGNATURE    0x04034B50u
#define CENTRAL_SIGNATURE  0x02014B50u
#define END_SIGNATURE      0x06054B50u
#define LOCAL_SIZE         30u
#define CENTRAL_SIZE       46u
#define END_SIZE           22u
#define COMMENT_MAX        65535u
#define METHOD_STORED      0u
#define METHOD_DEFLATED    8u
#define FLAG_ENCRYPTED     0x0001u
#define FLAG_UTF8          0x0800u
#define VERSION_NEEDED     20u
#define ATTRIBUTE_FOLDER   0x10u
#define SIZE_LIMIT         0xFFFFFFFEu
#define ENTRIES_LIMIT      0xFFFEu
#define DIRECTORY_LIMIT    (64u * 1024u * 1024u)
#define NAME_LIMIT         1024u
#define DEPTH_LIMIT        64u
#define COPY_SIZE          65536u
#define PROGRESS_MS        200u
#define REQUEST_LIMIT      (256u * 1024u)
#define FROM_START         0
#define FROM_END           2

static struct {
    char     progress_path[ARCHIVE_PATH_MAX];
    archive_progress_t progress;
    uint64_t told_ms;

    int32_t  file;
    uint32_t offset;
    uint8_t *directory;
    uint32_t directory_size;
    uint32_t directory_room;
    uint32_t entries;
    desktop_settings_t settings;
    uint8_t  copy[COPY_SIZE];
    deflate_encoder_t encoder;
    deflate_decoder_t decoder;
} a;

typedef struct {
    int32_t  in;
    int32_t  out;
    uint32_t left;
    uint32_t size;
    uint32_t crc;
} stream_t;

static void put16(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)v;
    p[1] = (uint8_t)(v >> 8);
}

static void put32(uint8_t *p, uint32_t v)
{
    put16(p, v);
    put16(p + 2, v >> 16);
}

static uint32_t get16(const uint8_t *p)
{
    return (uint32_t)p[0] | ((uint32_t)p[1] << 8);
}

static uint32_t get32(const uint8_t *p)
{
    return get16(p) | (get16(p + 2) << 16);
}

static bool fail(const char *what, const char *name)
{
    if (a.progress.error[0] == '\0') {
        snprintf(a.progress.error, sizeof(a.progress.error), "%s%s%s", what,
                 name != NULL ? ": " : "", name != NULL ? name : "");
    }
    return false;
}

static bool write_all(int32_t fd, const void *data, size_t size)
{
    const uint8_t *p = data;
    while (size != 0u) {
        const int64_t n = file_write(fd, p, size);
        if (n <= 0) return fail(TR("書き込めません (空き容量?)"), NULL);
        p += n;
        size -= (size_t)n;
    }
    return true;
}

static bool read_all(int32_t fd, void *data, size_t size)
{
    uint8_t *p = data;
    while (size != 0u) {
        const int64_t n = file_read(fd, p, size);
        if (n <= 0) return false;
        p += n;
        size -= (size_t)n;
    }
    return true;
}

void archive_progress_path(const char *request_path, char *out, uint32_t capacity)
{
    snprintf(out, capacity, "%s.progress", request_path);
}

static void tell_progress(bool force)
{
    const uint64_t now = get_uptime_ms();
    if (!force && now - a.told_ms < PROGRESS_MS) return;
    a.told_ms = now;
    char next[ARCHIVE_PATH_MAX + 8];
    snprintf(next, sizeof(next), "%s.new", a.progress_path);
    const int32_t fd = file_creat(next);
    if (fd < 0) return;
    const bool written = file_write(fd, &a.progress, sizeof(a.progress)) ==
                         (int64_t)sizeof(a.progress);
    (void)file_close(fd);
    if (written) (void)file_rename(next, a.progress_path);
}

bool archive_read_progress(const char *request_path, archive_progress_t *out)
{
    char path[ARCHIVE_PATH_MAX];
    archive_progress_path(request_path, path, sizeof(path));
    const int32_t fd = file_open(path, 0u);
    if (fd < 0) return false;
    archive_progress_t got;
    const bool whole = read_all(fd, &got, sizeof(got));
    (void)file_close(fd);
    if (!whole) return false;
    got.current[ARCHIVE_TEXT_MAX - 1] = '\0';
    got.error[ARCHIVE_TEXT_MAX - 1] = '\0';
    *out = got;
    return true;
}

static void dos_time(const char *path, uint32_t *date, uint32_t *clock)
{
    file_info_t info;
    struct tm t;
    *date = (1u << 5) | 1u;
    *clock = 0u;
    if (file_get_info(path, &info, 0u) < 0 || (info.flags & FILE_INFO_TIMES_REAL) == 0u ||
        !timezone_local(settings_timezone_rule(&a.settings), (time_t)info.mtime_sec, &t) ||
        t.tm_year < 80 || t.tm_year > 207) return;
    *date = ((uint32_t)(t.tm_year - 80) << 9) | ((uint32_t)(t.tm_mon + 1) << 5) |
            (uint32_t)t.tm_mday;
    *clock = ((uint32_t)t.tm_hour << 11) | ((uint32_t)t.tm_min << 5) | ((uint32_t)t.tm_sec / 2u);
}

static bool add_to_directory(const uint8_t *local, const char *name, uint32_t offset, bool folder)
{
    const uint32_t length = (uint32_t)strlen(name);
    const uint32_t need = CENTRAL_SIZE + length;
    if (a.entries >= ENTRIES_LIMIT) return fail(TR("項目が多すぎます"), NULL);
    if (a.directory_size + need > a.directory_room) {
        const uint32_t room = (a.directory_room + need) * 2u;
        uint8_t *more = realloc(a.directory, room);
        if (more == NULL) return fail(TR("メモリが足りません"), NULL);
        a.directory = more;
        a.directory_room = room;
    }
    uint8_t *p = &a.directory[a.directory_size];
    memset(p, 0, CENTRAL_SIZE);
    put32(p, CENTRAL_SIGNATURE);
    put16(p + 4, VERSION_NEEDED);
    memcpy(p + 6, local + 4, 24u);
    put16(p + 28, length);
    put32(p + 38, folder ? ATTRIBUTE_FOLDER : 0u);
    put32(p + 42, offset);
    memcpy(p + CENTRAL_SIZE, name, length);
    a.directory_size += need;
    ++a.entries;
    return true;
}

static bool put_compressed(void *context, const uint8_t *data, size_t size)
{
    stream_t *s = context;
    if (size > SIZE_LIMIT - s->size - a.offset) return fail(TR("4 GB を超える ZIP は作れません"), NULL);
    s->size += (uint32_t)size;
    return write_all(s->out, data, size);
}

static bool zip_one(const char *path, const char *name, bool folder)
{
    uint8_t header[LOCAL_SIZE] = {0};
    uint32_t date;
    uint32_t clock;
    const uint32_t start = a.offset;
    const uint32_t length = (uint32_t)strlen(name);
    dos_time(path, &date, &clock);
    put32(header, LOCAL_SIGNATURE);
    put16(header + 4, VERSION_NEEDED);
    put16(header + 6, FLAG_UTF8);
    put16(header + 8, folder ? METHOD_STORED : METHOD_DEFLATED);
    put16(header + 10, clock);
    put16(header + 12, date);
    put16(header + 26, length);
    if (!write_all(a.file, header, sizeof(header)) || !write_all(a.file, name, length)) return false;
    a.offset += LOCAL_SIZE + length;
    if (!folder) {
        stream_t s = {.out = a.file};
        uint32_t size = 0u;
        const int32_t in = file_open(path, 0u);
        if (in < 0) return fail(TR("読み取れません"), name);
        deflate_begin(&a.encoder, put_compressed, &s);
        int64_t n;
        bool good = true;
        while (good && (n = file_read(in, a.copy, sizeof(a.copy))) != 0) {
            if (n < 0) {
                good = fail(TR("読み取れません"), name);
            } else if ((uint64_t)size + (uint64_t)n > SIZE_LIMIT) {
                good = fail(TR("4 GB を超えるファイルは圧縮できません"), name);
            } else {
                s.crc = crc32_update(s.crc, a.copy, (size_t)n);
                size += (uint32_t)n;
                good = deflate_add(&a.encoder, a.copy, (size_t)n);
                a.progress.bytes += (uint64_t)n;
                tell_progress(false);
            }
        }
        (void)file_close(in);
        if (!good || !deflate_finish(&a.encoder)) return false;
        put32(header + 14, s.crc);
        put32(header + 18, s.size);
        put32(header + 22, size);
        a.offset += s.size;
        if (file_seek(a.file, (int64_t)start, FROM_START) < 0 ||
            !write_all(a.file, header, sizeof(header)) ||
            file_seek(a.file, (int64_t)a.offset, FROM_START) < 0) {
            return fail(TR("書き込めません"), name);
        }
    }
    ++a.progress.items;
    return add_to_directory(header, name, start, folder);
}

static bool zip_tree(const char *path, const char *name, uint32_t depth)
{
    file_stat_t st;
    file_info_t info;
    snprintf(a.progress.current, sizeof(a.progress.current), "%s", name);
    tell_progress(false);
    if (file_stat(path, &st) < 0 || !st.exists) return fail(TR("読み取れません"), name);
    if (!st.is_dir) return zip_one(path, name, false);
    if (depth >= DEPTH_LIMIT) return fail(TR("フォルダーが深すぎます"), name);
    if (file_get_info(path, &info, 0u) >= 0 && (info.flags & FILE_INFO_SYMLINK) != 0u) return true;

    char *next_path = malloc(ARCHIVE_PATH_MAX * 2u);
    char *next_name = malloc(NAME_LIMIT);
    bool good = next_path != NULL && next_name != NULL;
    if (good) {
        snprintf(next_name, NAME_LIMIT, "%s/", name);
        good = zip_one(path, next_name, true);
    }
    const int32_t dir = good ? file_opendir(path) : -1;
    if (good && dir < 0) good = fail(TR("フォルダーを開けません"), name);
    file_dirent_t entry;
    while (good && file_readdir(dir, &entry) > 0) {
        entry.name[sizeof(entry.name) - 1u] = '\0';
        if (strcmp(entry.name, ".") == 0 || strcmp(entry.name, "..") == 0) continue;
        const int n = snprintf(next_path, ARCHIVE_PATH_MAX * 2u, "%s/%s", path, entry.name);
        const int m = snprintf(next_name, NAME_LIMIT, "%s/%s", name, entry.name);
        if (n >= ARCHIVE_PATH_MAX || m >= (int)NAME_LIMIT) {
            good = fail(TR("パスが長すぎます"), entry.name);
            break;
        }
        good = zip_tree(next_path, next_name, depth + 1u);
    }
    if (dir >= 0) (void)file_closedir(dir);
    free(next_path);
    free(next_name);
    return good;
}

static bool zip_finish(void)
{
    uint8_t end[END_SIZE] = {0};
    if (a.directory_size > SIZE_LIMIT - a.offset) return fail(TR("4 GB を超える ZIP は作れません"), NULL);
    put32(end, END_SIGNATURE);
    put16(end + 8, a.entries);
    put16(end + 10, a.entries);
    put32(end + 12, a.directory_size);
    put32(end + 16, a.offset);
    return write_all(a.file, a.directory, a.directory_size) && write_all(a.file, end, sizeof(end));
}

static bool zip(const char *archive, const char *base, char *names)
{
    a.file = file_creat(archive);
    if (a.file < 0) return fail(TR("作成できません"), archive);
    bool good = true;
    while (good && *names != '\0') {
        char path[ARCHIVE_PATH_MAX];
        char *end = strchr(names, '\n');
        if (end != NULL) *end = '\0';
        const char *last = strrchr(names, '/');
        snprintf(path, sizeof(path), "%s/%s", base, names);
        good = zip_tree(path, last != NULL ? last + 1 : names, 0u);
        if (end == NULL) break;
        names = end + 1;
    }
    good = good && zip_finish();
    (void)file_close(a.file);
    if (!good) (void)file_unlink(archive);
    return good;
}

static bool valid_utf8(const uint8_t *p, uint32_t size)
{
    for (uint32_t i = 0u; i < size;) {
        const uint32_t more = p[i] < 0x80u ? 0u : p[i] >= 0xC2u && p[i] < 0xE0u ? 1u
                            : p[i] >= 0xE0u && p[i] < 0xF0u ? 2u
                            : p[i] >= 0xF0u && p[i] < 0xF5u ? 3u : 4u;
        if (more == 4u || i + more >= size + (more == 0u ? 1u : 0u)) return false;
        for (uint32_t k = 1u; k <= more; ++k) {
            if ((p[i + k] & 0xC0u) != 0x80u) return false;
        }
        i += more + 1u;
    }
    return true;
}

static uint32_t put_utf8(char *out, uint32_t cp)
{
    if (cp < 0x80u) {
        out[0] = (char)cp;
        return 1u;
    }
    if (cp < 0x800u) {
        out[0] = (char)(0xC0u | (cp >> 6));
        out[1] = (char)(0x80u | (cp & 63u));
        return 2u;
    }
    out[0] = (char)(0xE0u | (cp >> 12));
    out[1] = (char)(0x80u | ((cp >> 6) & 63u));
    out[2] = (char)(0x80u | (cp & 63u));
    return 3u;
}

static bool take_name(const uint8_t *raw, uint32_t size, bool utf8, char *out)
{
    uint32_t used = 0u;
    if (utf8 || valid_utf8(raw, size)) {
        if (size >= NAME_LIMIT || !valid_utf8(raw, size)) return false;
        memcpy(out, raw, size);
        used = size;
    } else {
        for (uint32_t i = 0u; i < size;) {
            uint32_t cp = 0u;
            size_t taken = 0u;
            if (used + 4u >= NAME_LIMIT ||
                cp932_decode_next(raw + i, size - i, &cp, &taken) != CP932_OK || taken == 0u ||
                cp > 0xFFFFu) return false;
            used += put_utf8(out + used, cp);
            i += (uint32_t)taken;
        }
    }
    out[used] = '\0';
    for (uint32_t i = 0u; i < used; ++i) {
        if (out[i] == '\\') out[i] = '/';
        if ((unsigned char)out[i] < 0x20u) return false;
    }
    return used != 0u;
}

static bool safe_name(const char *name)
{
    if (name[0] == '/' || (name[0] != '\0' && name[1] == ':')) return false;
    for (const char *p = name; *p != '\0';) {
        const char *end = strchr(p, '/');
        const size_t size = end != NULL ? (size_t)(end - p) : strlen(p);
        if (size == 0u || (size == 1u && p[0] == '.') ||
            (size == 2u && p[0] == '.' && p[1] == '.')) return false;
        if (end == NULL) break;
        p = end + 1;
    }
    return true;
}

static bool make_folders(char *path, size_t from)
{
    for (size_t i = from; path[i] != '\0'; ++i) {
        if (path[i] != '/') continue;
        file_stat_t st;
        path[i] = '\0';
        memset(&st, 0, sizeof(st));
        const bool there = file_stat(path, &st) >= 0 && st.exists;
        const bool good = there ? st.is_dir != 0u : file_mkdir(path) >= 0;
        path[i] = '/';
        if (!good) return false;
    }
    return true;
}

static int64_t get_compressed(void *context, uint8_t *data, size_t size)
{
    stream_t *s = context;
    if (size > s->left) size = s->left;
    if (size == 0u) return 0;
    const int64_t n = file_read(s->in, data, size);
    if (n > 0) s->left -= (uint32_t)n;
    return n;
}

static bool put_plain(void *context, const uint8_t *data, size_t size)
{
    stream_t *s = context;
    s->crc = crc32_update(s->crc, data, size);
    s->size += (uint32_t)size;
    a.progress.bytes += size;
    tell_progress(false);
    return write_all(s->out, data, size);
}

static bool copy_stored(stream_t *s, uint32_t limit)
{
    while (s->left != 0u && s->size < limit) {
        const int64_t n = get_compressed(s, a.copy, sizeof(a.copy));
        if (n <= 0 || !put_plain(s, a.copy, (size_t)n)) return false;
    }
    return true;
}

static bool unzip_one(const uint8_t *entry, const char *folder, const char *name)
{
    uint8_t local[LOCAL_SIZE];
    char path[ARCHIVE_PATH_MAX];
    const uint32_t flags = get16(entry + 8);
    const uint32_t method = get16(entry + 10);
    const uint32_t crc = get32(entry + 16);
    const uint32_t packed = get32(entry + 20);
    const uint32_t size = get32(entry + 24);
    const uint32_t offset = get32(entry + 42);
    const size_t length = strlen(name);
    const int n = snprintf(path, sizeof(path), "%s/%s", folder, name);
    if (n <= 0 || (size_t)n >= sizeof(path)) return fail(TR("パスが長すぎます"), name);
    if (!make_folders(path, strlen(folder) + 1u)) return fail(TR("フォルダーを作成できません"), name);
    if (length != 0u && name[length - 1u] == '/') return true;
    if ((flags & FLAG_ENCRYPTED) != 0u) return fail(TR("パスワード付きの ZIP は展開できません"), name);
    if (method != METHOD_STORED && method != METHOD_DEFLATED) {
        return fail(TR("対応していない圧縮方式です"), name);
    }
    if (packed == UINT32_MAX || size == UINT32_MAX || offset == UINT32_MAX) {
        return fail(TR("4 GB を超える ZIP には対応していません"), name);
    }
    if (file_seek(a.file, (int64_t)offset, FROM_START) < 0 ||
        !read_all(a.file, local, sizeof(local)) || get32(local) != LOCAL_SIGNATURE ||
        file_seek(a.file, (int64_t)offset + LOCAL_SIZE + get16(local + 26) + get16(local + 28),
                  FROM_START) < 0) {
        return fail(TR("ZIP が壊れています"), name);
    }
    stream_t s = {.in = a.file, .out = file_creat(path), .left = packed};
    if (s.out < 0) return fail(TR("作成できません"), name);
    const bool good = method == METHOD_STORED
                          ? copy_stored(&s, size)
                          : deflate_decode(&a.decoder, get_compressed, put_plain, &s, size);
    (void)file_close(s.out);
    if (!good || s.size != size || s.crc != crc) {
        (void)file_unlink(path);
        return fail(TR("ZIP が壊れています"), name);
    }
    ++a.progress.items;
    return true;
}

static bool read_directory(uint32_t *count)
{
    const int64_t size = file_seek(a.file, 0, FROM_END);
    if (size < (int64_t)END_SIZE) return false;
    const uint32_t tail = size < (int64_t)(COMMENT_MAX + END_SIZE) ? (uint32_t)size
                                                                   : COMMENT_MAX + END_SIZE;
    uint8_t *data = malloc(tail);
    if (data == NULL) return false;
    bool good = file_seek(a.file, size - (int64_t)tail, FROM_START) >= 0 &&
                read_all(a.file, data, tail);
    uint32_t at = tail - END_SIZE;
    while (good && get32(&data[at]) != END_SIGNATURE) {
        good = at != 0u;
        if (good) --at;
    }
    uint32_t offset = 0u;
    if (good) {
        *count = get16(&data[at + 10]);
        a.directory_size = get32(&data[at + 12]);
        offset = get32(&data[at + 16]);
        good = a.directory_size <= DIRECTORY_LIMIT &&
               (int64_t)offset + (int64_t)a.directory_size <= size;
    }
    free(data);
    if (!good) return false;
    a.directory = malloc((size_t)a.directory_size + 1u);
    return a.directory != NULL && file_seek(a.file, (int64_t)offset, FROM_START) >= 0 &&
           read_all(a.file, a.directory, a.directory_size);
}

static bool unzip(const char *archive, const char *folder)
{
    char name[NAME_LIMIT];
    uint32_t count = 0u;
    a.file = file_open(archive, 0u);
    if (a.file < 0) return fail(TR("開けません"), archive);
    if (!read_directory(&count)) {
        (void)file_close(a.file);
        return fail(TR("ZIP ファイルとして読めません"), NULL);
    }
    bool good = file_mkdir(folder) >= 0;
    if (!good) (void)fail(TR("フォルダーを作成できません"), folder);
    uint32_t at = 0u;
    for (uint32_t i = 0u; good && i < count; ++i) {
        const uint8_t *entry = &a.directory[at];
        if (a.directory_size - at < CENTRAL_SIZE || get32(entry) != CENTRAL_SIGNATURE) {
            good = fail(TR("ZIP が壊れています"), NULL);
            break;
        }
        const uint32_t length = get16(entry + 28);
        const uint32_t whole = CENTRAL_SIZE + length + get16(entry + 30) + get16(entry + 32);
        if (whole > a.directory_size - at) {
            good = fail(TR("ZIP が壊れています"), NULL);
        } else if (!take_name(entry + CENTRAL_SIZE, length, (get16(entry + 8) & FLAG_UTF8) != 0u,
                              name) || !safe_name(name)) {
            good = fail(TR("使えない名前の項目があります"), NULL);
        } else {
            snprintf(a.progress.current, sizeof(a.progress.current), "%s", name);
            good = unzip_one(entry, folder, name);
        }
        at += whole;
    }
    (void)file_close(a.file);
    return good;
}

static char *next_line(char **text)
{
    char *line = *text;
    char *end = strchr(line, '\n');
    if (end != NULL) {
        *end = '\0';
        *text = end + 1;
    } else {
        *text = line + strlen(line);
    }
    return line;
}

int archive_helper(const char *request_path)
{
    archive_progress_path(request_path, a.progress_path, sizeof(a.progress_path));
    (void)settings_load(&a.settings);
    char *text = calloc(REQUEST_LIMIT + 1u, 1u);
    const int32_t fd = file_open(request_path, 0u);
    bool good = text != NULL && fd >= 0 && file_read(fd, text, REQUEST_LIMIT) > 0;
    if (fd >= 0) (void)file_close(fd);
    if (good) {
        char *rest = text;
        const char *op = next_line(&rest);
        const char *archive = next_line(&rest);
        const char *folder = next_line(&rest);
        good = strcmp(op, "zip") == 0 ? zip(archive, folder, rest)
             : strcmp(op, "unzip") == 0 ? unzip(archive, folder)
             : strcmp(op, "download") == 0 ? download(archive, folder, &a.progress, tell_progress)
                                        : fail(TR("要求が正しくありません"), NULL);
    } else {
        (void)fail(TR("要求を読めません"), NULL);
    }
    a.progress.finished = true;
    tell_progress(true);
    free(text);
    free(a.directory);
    return good ? 0 : 1;
}
