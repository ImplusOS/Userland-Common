/*
 * Host tests for the file manager's model and its copy / move / delete
 * engine (FM_Model.c, FM_Jobs.c), built against the host libc with the
 * native file API mapped onto a scratch directory -- `make test`.
 *
 * The stubs keep the two kernel behaviours the engine is written around:
 * a directory cannot be renamed (vfs_rename handles files only), and
 * unlinking a directory that still has entries fails (the real tmpfs would
 * orphan them; the engine must never ask).
 */

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "FM.h"

fm_state_t g;
static ui_app_t g_app_storage;
static char g_root[512];
static int  g_failures;

#define CHECK(cond) do { if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, #cond); ++g_failures; } } while (0)

static void real(const char *path, char *out, size_t cap) { snprintf(out, cap, "%s%s", g_root, path); }

/* ---------------------------------------------------------------- stubs */

uint64_t get_uptime_ms(void)
{
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000u + (uint64_t)ts.tv_nsec / 1000000u;
}

void ui_redraw(void) {}

void fm_status(const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(g.message, sizeof(g.message), fmt, ap);
    va_end(ap);
}

const theme_t *fm_theme(void) { return &g_app_storage.theme; }

int32_t file_open(const char *path, uint64_t flags)
{
    char r[1024]; real(path, r, sizeof(r));
    int fd = open(r, flags == 0 ? O_RDONLY : flags == 1 ? O_WRONLY : O_RDWR);
    return fd < 0 ? -2 : fd;
}

int32_t file_creat(const char *path)
{
    char r[1024]; real(path, r, sizeof(r));
    int fd = open(r, O_WRONLY | O_CREAT | O_TRUNC, 0644);
    return fd < 0 ? -2 : fd;
}

int64_t file_read(int32_t fd, void *b, uint64_t n) { ssize_t r = read(fd, b, n); return r < 0 ? -5 : r; }
int64_t file_write(int32_t fd, const void *b, uint64_t n) { ssize_t r = write(fd, b, n); return r < 0 ? -5 : r; }
int32_t file_truncate(int32_t fd, uint64_t len) { return ftruncate(fd, (off_t)len) == 0 ? 0 : -5; }
int64_t file_seek(int32_t fd, int64_t off, int32_t whence) { return lseek(fd, off, whence); }
int32_t file_close(int32_t fd) { return close(fd) == 0 ? 0 : -9; }

int32_t file_mkdir(const char *path)
{
    char r[1024]; real(path, r, sizeof(r));
    return mkdir(r, 0755) == 0 ? 0 : -5;
}

int32_t file_unlink(const char *path)
{
    char r[1024]; real(path, r, sizeof(r));
    struct stat st;
    if (lstat(r, &st) != 0) return -2;
    if (S_ISDIR(st.st_mode)) return rmdir(r) == 0 ? 0 : -5;   /* fails when not empty */
    return unlink(r) == 0 ? 0 : -5;
}

int32_t file_rename(const char *a, const char *b)
{
    char ra[1024], rb[1024]; real(a, ra, sizeof(ra)); real(b, rb, sizeof(rb));
    struct stat st;
    if (stat(ra, &st) != 0 || S_ISDIR(st.st_mode)) return -5;   /* files only, like vfs_rename */
    return rename(ra, rb) == 0 ? 0 : -5;
}

static DIR *g_dirs[64];

int32_t file_opendir(const char *path)
{
    char r[1024]; real(path, r, sizeof(r));
    DIR *d = opendir(r);
    if (!d) return -2;
    for (int i = 0; i < 64; ++i) if (!g_dirs[i]) { g_dirs[i] = d; return i; }
    closedir(d);
    return -24;
}

int32_t file_readdir(int32_t h, file_dirent_t *out)
{
    struct dirent *e = readdir(g_dirs[h]);
    if (!e) return 0;
    memset(out, 0, sizeof(*out));
    snprintf(out->name, sizeof(out->name), "%s", e->d_name);
    char r[1024];
    snprintf(r, sizeof(r), "%s", e->d_name);
    struct stat st;
    /* the directory's own path is not kept; stat through /proc-less fstatat */
    if (fstatat(dirfd(g_dirs[h]), e->d_name, &st, 0) == 0) {
        out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
        out->size = (uint32_t)st.st_size;
    }
    return 1;
}

int32_t file_closedir(int32_t h) { closedir(g_dirs[h]); g_dirs[h] = NULL; return 0; }

int32_t file_stat(const char *path, file_stat_t *out)
{
    char r[1024]; real(path, r, sizeof(r));
    struct stat st;
    memset(out, 0, sizeof(*out));
    if (stat(r, &st) != 0) return -2;
    out->exists = 1;
    out->is_dir = S_ISDIR(st.st_mode) ? 1u : 0u;
    out->size = (uint32_t)st.st_size;
    return 0;
}

int32_t file_get_info(const char *path, file_info_t *out, uint32_t want)
{
    char r[1024]; real(path, r, sizeof(r));
    struct stat st;
    memset(out, 0, sizeof(*out));
    if (lstat(r, &st) != 0) return -2;
    out->mtime_sec = st.st_mtime;
    out->flags = FILE_INFO_TIMES_REAL;
    if (S_ISLNK(st.st_mode)) out->flags |= FILE_INFO_SYMLINK;
    if ((want & FILE_INFO_WANT_WRITABLE) && S_ISDIR(st.st_mode)) out->flags |= FILE_INFO_WRITABLE;
    return 0;
}

/* ---------------------------------------------------------------- helpers */

static void put_file(const char *path, const char *text)
{
    int fd = file_creat(path);
    CHECK(fd >= 0);
    if (fd >= 0) { CHECK(file_write(fd, text, strlen(text)) == (int64_t)strlen(text)); file_close(fd); }
}

static void put_big(const char *path, size_t n)
{
    int fd = file_creat(path);
    char *b = malloc(n);
    for (size_t i = 0; i < n; ++i) b[i] = (char)(i * 7u);
    CHECK(file_write(fd, b, n) == (int64_t)n);
    file_close(fd);
    free(b);
}

static bool same_bytes(const char *a, const char *b)
{
    char ra[1024], rb[1024]; real(a, ra, sizeof(ra)); real(b, rb, sizeof(rb));
    FILE *fa = fopen(ra, "rb"), *fb = fopen(rb, "rb");
    bool same = fa && fb;
    while (same) {
        int ca = fgetc(fa), cb = fgetc(fb);
        if (ca != cb) same = false;
        if (ca == EOF || cb == EOF) break;
    }
    if (fa) fclose(fa);
    if (fb) fclose(fb);
    return same;
}

static bool exists(const char *path) { return fm_path_exists(path, NULL); }

static void run_job(void)
{
    for (int i = 0; i < 100000 && fm_job_active(); ++i) fm_job_tick();
    CHECK(!fm_job_active());
}

static void select_names(const char *a, const char *b)
{
    fm_select_all(false);
    int32_t v = fm_find_view_index(a);
    CHECK(v >= 0);
    if (v >= 0) fm_view_entry(v)->selected = 1;
    if (b) {
        v = fm_find_view_index(b);
        CHECK(v >= 0);
        if (v >= 0) fm_view_entry(v)->selected = 1;
    }
}

/* ---------------------------------------------------------------- tests */

static void test_paths(void)
{
    char out[FM_PATH_MAX];
    fm_clean_path("/tmp//Downloads/./a/../", out, sizeof(out));
    CHECK(strcmp(out, "/tmp/Downloads") == 0);
    fm_clean_path("..", out, sizeof(out));
    CHECK(strcmp(out, "/") == 0);
    fm_clean_path("usr/bin", out, sizeof(out));
    CHECK(strcmp(out, "/usr/bin") == 0);
    fm_parent("/tmp/x", out, sizeof(out));
    CHECK(strcmp(out, "/tmp") == 0);
    fm_parent("/tmp", out, sizeof(out));
    CHECK(strcmp(out, "/") == 0);
    CHECK(fm_is_inside("/a/b/c", "/a/b"));
    CHECK(!fm_is_inside("/a/bc", "/a/b"));
    CHECK(fm_is_inside("/a/b", "/a/b"));
    CHECK(strcmp(fm_basename("/tmp/Downloads/SteamSetup.exe"), "SteamSetup.exe") == 0);
}

static void test_kinds_and_format(void)
{
    CHECK(fm_kind_of("SteamSetup.exe", false) == KIND_WIN_EXE);
    CHECK(fm_kind_of("SETUP.EXE", false) == KIND_WIN_EXE);
    CHECK(fm_kind_of("Wine.ELF", false) == KIND_NATIVE_APP);
    CHECK(fm_kind_of("prog.elf", false) == KIND_FILE);
    CHECK(fm_kind_of("notes.txt", false) == KIND_TEXT);
    CHECK(fm_kind_of("Downloads", true) == KIND_FOLDER);
    fm_entry_t e = {0};
    char buf[64];
    snprintf(e.name, sizeof(e.name), "archive.foo");
    CHECK(strcmp(fm_kind_label(&e, buf, sizeof(buf)), "FOO ファイル") == 0);
    char s[64];
    fm_format_size(2380800u, s, sizeof(s));
    CHECK(strcmp(s, "2,325 KB") == 0);
    fm_format_size(1u, s, sizeof(s));
    CHECK(strcmp(s, "1 KB") == 0);
    fm_format_size_exact(2380800u, s, sizeof(s));
    CHECK(strcmp(s, "2.27 MB (2,380,800 バイト)") == 0);
    fm_format_time(1764318000, s, sizeof(s));      /* 2025-11-28 08:20:00 UTC */
    CHECK(strcmp(s, "2025/11/28 08:20") == 0);
}

static void test_listing_and_sort(void)
{
    file_mkdir("/list");
    put_file("/list/file10.txt", "x");
    put_file("/list/file2.txt", "xx");
    put_file("/list/File1.txt", "xxx");
    put_file("/list/.hidden", "h");
    file_mkdir("/list/zdir");
    CHECK(fm_load("/list"));
    /* folders first, natural order, hidden files hidden */
    CHECK(g.view_count == 4);
    CHECK(strcmp(fm_view_entry(0)->name, "zdir") == 0);
    CHECK(strcmp(fm_view_entry(1)->name, "File1.txt") == 0);
    CHECK(strcmp(fm_view_entry(2)->name, "file2.txt") == 0);
    CHECK(strcmp(fm_view_entry(3)->name, "file10.txt") == 0);
    g.sort = SORT_SIZE; g.sort_desc = true;
    fm_rebuild_view();
    CHECK(strcmp(fm_view_entry(0)->name, "zdir") == 0);
    CHECK(strcmp(fm_view_entry(1)->name, "File1.txt") == 0);   /* 3 bytes */
    g.sort = SORT_NAME; g.sort_desc = false;
    g.show_hidden = true;
    fm_rebuild_view();
    CHECK(g.view_count == 5);
    g.show_hidden = false;
    fm_edit_set(&g.search, "FILE1");          /* File1.txt and file10.txt */
    fm_rebuild_view();
    CHECK(g.view_count == 2);
    fm_edit_set(&g.search, "le2");
    fm_rebuild_view();
    CHECK(g.view_count == 1 && strcmp(fm_view_entry(0)->name, "file2.txt") == 0);
    fm_edit_set(&g.search, "");
    fm_rebuild_view();
    /* a re-listing notices a new file and keeps the selection */
    select_names("file2.txt", NULL);
    CHECK(!fm_relist(false));
    put_file("/list/new.txt", "n");
    CHECK(fm_relist(false));
    CHECK(fm_find_view_index("new.txt") >= 0);
    CHECK(fm_single_selection() && strcmp(fm_single_selection()->name, "file2.txt") == 0);
}

static void test_unique_names(void)
{
    char out[FM_NAME_MAX];
    file_mkdir("/u");
    put_file("/u/a.txt", "1");
    CHECK(fm_unique_name("/u", "b.txt", false, out, sizeof(out)) && strcmp(out, "b.txt") == 0);
    CHECK(fm_unique_name("/u", "a.txt", false, out, sizeof(out)) && strcmp(out, "a (2).txt") == 0);
    CHECK(fm_unique_name("/u", "a.txt", true, out, sizeof(out)) && strcmp(out, "a - コピー.txt") == 0);
    put_file("/u/a - コピー.txt", "1");
    CHECK(fm_unique_name("/u", "a.txt", true, out, sizeof(out)) && strcmp(out, "a - コピー (2).txt") == 0);
    file_mkdir("/u/新しいフォルダー");
    CHECK(fm_unique_name("/u", "新しいフォルダー", false, out, sizeof(out)) &&
          strcmp(out, "新しいフォルダー (2)") == 0);
    file_mkdir("/u/v1.2");
    CHECK(fm_unique_name("/u", "v1.2", false, out, sizeof(out)) && strcmp(out, "v1.2 (2)") == 0);
}

static void test_copy_move_delete(void)
{
    /* a tree with a file bigger than one chunk */
    file_mkdir("/src");
    file_mkdir("/src/tree");
    file_mkdir("/src/tree/sub");
    put_file("/src/tree/a.txt", "alpha");
    put_big("/src/tree/sub/big.bin", 600u * 1024u + 17u);
    put_file("/src/one.txt", "one");
    file_mkdir("/dst");

    /* copy tree + one.txt into /dst */
    CHECK(fm_load("/src"));
    g.cwd_writable = true;
    select_names("tree", "one.txt");
    fm_clipboard_set(false);
    CHECK(g.clip_count == 2);
    CHECK(fm_load("/dst"));
    g.cwd_writable = true;
    fm_paste();
    run_job();
    CHECK(same_bytes("/src/tree/sub/big.bin", "/dst/tree/sub/big.bin"));
    CHECK(same_bytes("/src/tree/a.txt", "/dst/tree/a.txt"));
    CHECK(same_bytes("/src/one.txt", "/dst/one.txt"));
    CHECK(fm_find_view_index("tree") >= 0 && fm_view_entry(fm_find_view_index("tree"))->selected);

    /* pasting the same again: unique names, not overwrites */
    fm_paste();
    run_job();
    CHECK(exists("/dst/tree (2)/sub/big.bin"));
    CHECK(exists("/dst/one (2).txt"));

    /* copying into the folder it came from */
    CHECK(fm_load("/dst"));
    select_names("one.txt", NULL);
    fm_clipboard_set(false);
    fm_paste();
    run_job();
    CHECK(exists("/dst/one - コピー.txt"));

    /* cut + paste moves a folder (no directory rename: piece by piece) */
    CHECK(fm_load("/dst"));
    select_names("tree (2)", NULL);
    fm_clipboard_set(true);
    file_mkdir("/moved");
    CHECK(fm_load("/moved"));
    g.cwd_writable = true;
    fm_paste();
    run_job();
    CHECK(!exists("/dst/tree (2)"));
    CHECK(same_bytes("/src/tree/sub/big.bin", "/moved/tree (2)/sub/big.bin"));
    fm_clipboard_refresh(true);
    CHECK(g.clip_count == 0);   /* a finished move empties the clipboard */

    /* a folder cannot be pasted into itself */
    CHECK(fm_load("/moved"));
    select_names("tree (2)", NULL);
    fm_clipboard_set(false);
    CHECK(fm_load("/moved/tree (2)/sub"));
    g.cwd_writable = true;
    fm_paste();
    CHECK(!fm_job_active());
    CHECK(!exists("/moved/tree (2)/sub/tree (2)"));

    /* renaming a folder */
    CHECK(fm_load("/moved"));
    CHECK(fm_move_one("/moved/tree (2)", "/moved/renamed", true));
    run_job();
    CHECK(!exists("/moved/tree (2)"));
    CHECK(exists("/moved/renamed/sub/big.bin"));

    /* delete, recursively */
    CHECK(fm_load("/dst"));
    g.cwd_writable = true;
    fm_select_all(true);
    fm_delete_selection();
    run_job();
    CHECK(fm_load("/dst"));
    CHECK(g.view_count == 0);
    CHECK(fm_job_status()->errors == 0);
}

int main(void)
{
    char tmpl[] = "/tmp/fmtest.XXXXXX";
    if (!mkdtemp(tmpl)) return 2;
    snprintf(g_root, sizeof(g_root), "%s", tmpl);
    g.app = &g_app_storage;
    g.focus_index = -1;
    g.anchor_index = -1;
    snprintf(g.cwd, sizeof(g.cwd), "\x01");
    file_mkdir("/run");          /* where the clipboard lives */

    test_paths();
    test_kinds_and_format();
    test_listing_and_sort();
    test_unique_names();
    test_copy_move_delete();

    char cmd[600];
    snprintf(cmd, sizeof(cmd), "rm -rf '%s'", g_root);
    if (system(cmd) != 0) fprintf(stderr, "could not remove %s\n", g_root);
    /* the clipboard path is absolute, under the fake root */
    if (g_failures) { fprintf(stderr, "FM_Test: %d failure(s)\n", g_failures); return 1; }
    printf("FM_Test: all passed\n");
    return 0;
}
