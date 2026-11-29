/*
 * Copy, move and delete -- and the clipboard they start from.
 *
 * A job never runs to completion inside one call. Copying a Wine prefix or
 * a browser profile is hundreds of megabytes, and the window has to keep
 * painting and answering its close button meanwhile, so the work is a
 * stack of small steps that fm_job_tick() takes from for a few
 * milliseconds per frame:
 *
 *   W_COPY src dst   a file: start copying it chunk by chunk;
 *                    a folder: create dst, push a W_COPY per child
 *   W_MOVE src dst   rename if the filesystem can (files on one tmpfs);
 *                    otherwise as W_COPY, then remove src (a folder: a
 *                    W_RMDIR pushed under its children, so it runs last)
 *   W_DELETE path    a file: unlink; a folder: W_RMDIR under a W_DELETE
 *                    per child
 *   W_RMDIR path     remove a folder that should now be empty
 *
 * Folders are recursed in userland because the kernel has no rmdir and no
 * directory rename: tmpfs unlink() of a folder drops only the folder's own
 * node, which would leave its children reachable under a name that no
 * longer lists, and vfs_rename() renames files only.
 *
 * The clipboard is a small file in /run (tmpfs), so every file manager
 * window -- each is its own process -- shares one: "copy" or "cut" on the
 * first line, then one absolute path per line.
 */

#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Process.h"

#define CLIPBOARD_PATH   "/run/com.ImplusOS.filemanager.clipboard"
#define CLIPBOARD_MAX    (64u * 1024u)
#define CHUNK            (256u * 1024u)
#define TICK_BUDGET_MS   24u
#define SELECT_AFTER_MAX 64u

typedef enum { W_COPY = 0, W_MOVE, W_DELETE, W_RMDIR } work_type_t;

typedef struct {
    uint8_t type;       /* work_type_t */
    uint8_t is_dir;
    char   *src;
    char   *dst;
} work_t;

static work_t   *g_stack;
static uint32_t  g_sp, g_cap;
static fm_job_status_t g_job;
static bool      g_clear_clipboard_after;
static char      g_select_names[SELECT_AFTER_MAX][FM_NAME_MAX];
static uint32_t  g_select_count;

/* the file being copied, across ticks */
static struct {
    bool     active;
    int32_t  in, out;
    uint64_t size, off;
    bool     remove_src;
    char     src[FM_PATH_MAX], dst[FM_PATH_MAX];
} g_fc;

static uint8_t *g_chunk;

/* ------------------------------------------------------------ clipboard */

static char *read_small_file(const char *path, uint32_t max, uint32_t *len)
{
    int32_t fd = file_open(path, 0);
    if (fd < 0) return NULL;
    char *buf = malloc(max + 1u);
    uint32_t got = 0;
    while (buf && got < max) {
        int64_t n = file_read(fd, buf + got, max - got);
        if (n <= 0) break;
        got += (uint32_t)n;
    }
    file_close(fd);
    if (!buf) return NULL;
    buf[got] = '\0';
    if (len) *len = got;
    return buf;
}

static bool write_small_file(const char *path, const char *data, uint32_t len)
{
    int32_t fd = file_open(path, 1);
    if (fd < 0) fd = file_creat(path);
    if (fd < 0) return false;
    (void)file_truncate(fd, 0);
    bool ok = file_write(fd, data, len) == (int64_t)len;
    file_close(fd);
    return ok;
}

void fm_clipboard_set(bool cut)
{
    size_t cap = CLIPBOARD_MAX, o = 0;
    char *buf = malloc(cap);
    if (!buf) return;
    o += (size_t)snprintf(buf, cap, "%s\n", cut ? "cut" : "copy");
    uint32_t n = 0;
    for (uint32_t v = 0; v < g.view_count; ++v) {
        const fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        char full[FM_PATH_MAX];
        fm_join(g.cwd, e->name, full, sizeof(full));
        size_t need = strlen(full) + 1;
        if (o + need + 1 >= cap) break;
        o += (size_t)snprintf(buf + o, cap - o, "%s\n", full);
        ++n;
    }
    if (n > 0 && write_small_file(CLIPBOARD_PATH, buf, (uint32_t)o)) {
        g.clip_cut = cut;
        g.clip_count = n;
        fm_status(cut ? "%u 個の項目を切り取りました" : "%u 個の項目をコピーしました", n);
    }
    free(buf);
    g.clip_checked_ms = get_uptime_ms();
}

/* Iterate the clipboard: returns the mode and calls `each` per path. */
typedef void (*clip_each_t)(const char *path, void *user);

static int clipboard_read(clip_each_t each, void *user)
{
    uint32_t len = 0;
    char *buf = read_small_file(CLIPBOARD_PATH, CLIPBOARD_MAX, &len);
    if (!buf) return -1;
    int mode = -1;
    char *line = buf;
    bool first = true;
    while (*line) {
        char *nl = strchr(line, '\n');
        if (nl) *nl = '\0';
        if (first) {
            mode = strcmp(line, "cut") == 0 ? 1 : (strcmp(line, "copy") == 0 ? 0 : -1);
            first = false;
        } else if (line[0] == '/' && each) {
            each(line, user);
        }
        if (!nl) break;
        line = nl + 1;
    }
    free(buf);
    return mode;
}

static void count_each(const char *path, void *user) { (void)path; ++*(uint32_t *)user; }

void fm_clipboard_refresh(bool force)
{
    uint64_t now = get_uptime_ms();
    if (!force && now - g.clip_checked_ms < 1000u) return;
    g.clip_checked_ms = now;
    uint32_t n = 0;
    int mode = clipboard_read(count_each, &n);
    g.clip_cut = mode == 1;
    g.clip_count = mode >= 0 ? n : 0;
}

/* Paint asks per entry; answer from a cached copy of the list. */
static char    *g_cut_cache;
static uint64_t g_cut_cache_ms;

bool fm_clipboard_has_cut(const char *path)
{
    if (!g.clip_cut || g.clip_count == 0) return false;
    uint64_t now = get_uptime_ms();
    if (!g_cut_cache || now - g_cut_cache_ms > 1000u) {
        free(g_cut_cache);
        g_cut_cache = read_small_file(CLIPBOARD_PATH, CLIPBOARD_MAX, NULL);
        g_cut_cache_ms = now;
    }
    if (!g_cut_cache) return false;
    size_t n = strlen(path);
    for (const char *p = g_cut_cache; (p = strstr(p, path)) != NULL; p += n) {
        if ((p == g_cut_cache || p[-1] == '\n') && (p[n] == '\n' || p[n] == '\0'))
            return true;
    }
    return false;
}

static void clipboard_clear(void)
{
    (void)file_unlink(CLIPBOARD_PATH);
    g.clip_count = 0;
    g.clip_cut = false;
    free(g_cut_cache);
    g_cut_cache = NULL;
}

/* ------------------------------------------------------------ names */

/* "name.ext" in `dir` if free; otherwise "name - コピー.ext" (a copy into
 * the folder it came from) or "name (2).ext", counting up. */
bool fm_unique_name(const char *dir, const char *name, bool copy_suffix,
                    char *out, size_t cap)
{
    char full[FM_PATH_MAX];
    if (!copy_suffix) {
        fm_join(dir, name, full, sizeof(full));
        if (!fm_path_exists(full, NULL)) { snprintf(out, cap, "%s", name); return true; }
    }
    char stem[FM_NAME_MAX], ext[FM_NAME_MAX] = "";
    snprintf(stem, sizeof(stem), "%s", name);
    bool is_dir = false;
    char src_full[FM_PATH_MAX];
    fm_join(dir, name, src_full, sizeof(src_full));
    (void)fm_path_exists(src_full, &is_dir);
    char *dot = strrchr(stem, '.');
    if (!is_dir && dot && dot != stem) {
        snprintf(ext, sizeof(ext), "%s", dot);
        *dot = '\0';
    }
    for (uint32_t i = 1; i < 1000; ++i) {
        char cand[FM_NAME_MAX + 32];
        if (copy_suffix && i == 1)
            snprintf(cand, sizeof(cand), "%s - コピー%s", stem, ext);
        else if (copy_suffix)
            snprintf(cand, sizeof(cand), "%s - コピー (%u)%s", stem, i, ext);
        else
            snprintf(cand, sizeof(cand), "%s (%u)%s", stem, i + 1u, ext);
        if (strlen(cand) >= FM_NAME_MAX) return false;
        fm_join(dir, cand, full, sizeof(full));
        if (!fm_path_exists(full, NULL)) { snprintf(out, cap, "%s", cand); return true; }
    }
    return false;
}

/* ------------------------------------------------------------ stack */

static char *dup_str(const char *s)
{
    if (!s) return NULL;
    size_t n = strlen(s) + 1;
    char *d = malloc(n);
    if (d) memcpy(d, s, n);
    return d;
}

static bool push(work_type_t type, const char *src, const char *dst, bool is_dir)
{
    if (g_sp == g_cap) {
        uint32_t cap = g_cap ? g_cap * 2u : 64u;
        work_t *s = realloc(g_stack, (size_t)cap * sizeof(*s));
        if (!s) return false;
        g_stack = s;
        g_cap = cap;
    }
    work_t *w = &g_stack[g_sp];
    w->type = (uint8_t)type;
    w->is_dir = is_dir ? 1u : 0u;
    w->src = dup_str(src);
    w->dst = dup_str(dst);
    if (!w->src || (dst && !w->dst)) { free(w->src); free(w->dst); return false; }
    ++g_sp;
    return true;
}

static void job_error(const char *what, const char *path)
{
    ++g_job.errors;
    if (!g_job.first_error[0])
        snprintf(g_job.first_error, sizeof(g_job.first_error), "%s: %s", what, fm_basename(path));
}

/* Push one work item per child of `dir`, in reverse so they run in order. */
static bool push_children(work_type_t type, const char *dir, const char *dst_dir)
{
    int32_t d = file_opendir(dir);
    if (d < 0) { job_error("フォルダーを開けません", dir); return false; }
    uint32_t base = g_sp;
    file_dirent_t de;
    while (file_readdir(d, &de) > 0) {
        de.name[sizeof(de.name) - 1] = '\0';
        if (!de.name[0] || strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0) continue;
        char s[FM_PATH_MAX], t[FM_PATH_MAX];
        fm_join(dir, de.name, s, sizeof(s));
        if (dst_dir) fm_join(dst_dir, de.name, t, sizeof(t));
        if (!push(type, s, dst_dir ? t : NULL, de.is_dir != 0)) break;
    }
    file_closedir(d);
    for (uint32_t i = base, j = g_sp ? g_sp - 1u : 0u; i < j; ++i, --j) {
        work_t t = g_stack[i]; g_stack[i] = g_stack[j]; g_stack[j] = t;
    }
    return true;
}

static bool dir_is_empty(const char *dir)
{
    int32_t d = file_opendir(dir);
    if (d < 0) return true;
    file_dirent_t de;
    bool empty = true;
    while (file_readdir(d, &de) > 0) {
        de.name[sizeof(de.name) - 1] = '\0';
        if (!de.name[0] || strcmp(de.name, ".") == 0 || strcmp(de.name, "..") == 0) continue;
        empty = false;
        break;
    }
    file_closedir(d);
    return empty;
}

/* ------------------------------------------------------------ steps */

static void file_copy_abort(void)
{
    if (!g_fc.active) return;
    if (g_fc.in >= 0) file_close(g_fc.in);
    if (g_fc.out >= 0) file_close(g_fc.out);
    (void)file_unlink(g_fc.dst);
    g_fc.active = false;
}

static bool file_copy_start(const char *src, const char *dst, bool remove_src)
{
    memset(&g_fc, 0, sizeof(g_fc));
    g_fc.in = file_open(src, 0);
    if (g_fc.in < 0) { job_error("読み取れません", src); return false; }
    int64_t end = file_seek(g_fc.in, 0, 2 /* SEEK_END */);
    (void)file_seek(g_fc.in, 0, 0);
    g_fc.size = end > 0 ? (uint64_t)end : 0u;
    g_fc.out = file_creat(dst);
    if (g_fc.out < 0) g_fc.out = file_open(dst, 1);
    if (g_fc.out < 0) {
        file_close(g_fc.in);
        job_error("作成できません", dst);
        return false;
    }
    (void)file_truncate(g_fc.out, 0);
    snprintf(g_fc.src, sizeof(g_fc.src), "%s", src);
    snprintf(g_fc.dst, sizeof(g_fc.dst), "%s", dst);
    g_fc.remove_src = remove_src;
    g_fc.active = true;
    snprintf(g_job.current, sizeof(g_job.current), "%s", fm_basename(src));
    return true;
}

/* Copy one chunk; false once the file is finished (or failed). */
static bool file_copy_step(void)
{
    if (!g_chunk) g_chunk = malloc(CHUNK);
    if (!g_chunk) { job_error("メモリが足りません", g_fc.src); file_copy_abort(); return false; }
    int64_t n = file_read(g_fc.in, g_chunk, CHUNK);
    if (n < 0) { job_error("読み取りに失敗しました", g_fc.src); file_copy_abort(); return false; }
    if (n > 0) {
        if (file_write(g_fc.out, g_chunk, (uint64_t)n) != n) {
            job_error("書き込みに失敗しました (空き容量?)", g_fc.dst);
            file_copy_abort();
            return false;
        }
        g_fc.off += (uint64_t)n;
        g_job.bytes_done += (uint64_t)n;
        if ((uint64_t)n == CHUNK) return true;
    }
    file_close(g_fc.in);
    file_close(g_fc.out);
    g_fc.active = false;
    if (g_fc.remove_src && file_unlink(g_fc.src) < 0) job_error("移動元を削除できません", g_fc.src);
    ++g_job.items_done;
    return false;
}

static void run_one(work_t *w)
{
    snprintf(g_job.current, sizeof(g_job.current), "%s", fm_basename(w->src));
    switch ((work_type_t)w->type) {
    case W_COPY:
    case W_MOVE: {
        bool move = w->type == W_MOVE;
        if (fm_is_inside(w->dst, w->src)) {
            job_error("移動先が移動元のフォルダーの中です", w->src);
            break;
        }
        if (move && file_rename(w->src, w->dst) >= 0) { ++g_job.items_done; break; }
        if (!w->is_dir) { (void)file_copy_start(w->src, w->dst, move); break; }
        bool exists_dir = false;
        if (file_mkdir(w->dst) < 0 && !(fm_path_exists(w->dst, &exists_dir) && exists_dir)) {
            job_error("フォルダーを作成できません", w->dst);
            break;
        }
        ++g_job.items_done;
        if (move) {
            char *src = dup_str(w->src), *dst = dup_str(w->dst);
            if (src && dst && push(W_RMDIR, src, NULL, true))
                (void)push_children(W_MOVE, src, dst);
            free(src); free(dst);
        } else {
            char *src = dup_str(w->src), *dst = dup_str(w->dst);
            if (src && dst) (void)push_children(W_COPY, src, dst);
            free(src); free(dst);
        }
        break;
    }
    case W_DELETE:
        if (!w->is_dir) {
            if (file_unlink(w->src) < 0) job_error("削除できません", w->src);
            else ++g_job.items_done;
            break;
        } else {
            char *src = dup_str(w->src);
            if (src && push(W_RMDIR, src, NULL, true)) (void)push_children(W_DELETE, src, NULL);
            free(src);
        }
        break;
    case W_RMDIR:
        if (!dir_is_empty(w->src)) { job_error("フォルダーが空になりませんでした", w->src); break; }
        if (file_unlink(w->src) < 0) job_error("フォルダーを削除できません", w->src);
        else ++g_job.items_done;
        break;
    }
}

static void job_finish(void)
{
    const char *verb = g_job.rename ? "名前の変更" :
                       g_job.op == JOB_COPY ? "コピー" :
                       g_job.op == JOB_MOVE ? "移動" : "削除";
    bool cancelled = g_job.cancel;
    if (cancelled) fm_status("%sを取り消しました", verb);
    else if (g_job.errors)
        fm_status("%sを完了できませんでした (%u 件のエラー) — %s", verb, g_job.errors,
                  g_job.first_error);
    else fm_status("%sが完了しました", verb);
    if (g_clear_clipboard_after && !cancelled && !g_job.errors) clipboard_clear();
    g_clear_clipboard_after = false;
    bool same_folder = strcmp(g_job.dest_dir, g.cwd) == 0;
    g_job.op = JOB_NONE;
    (void)fm_relist(true);
    if (same_folder && g_select_count) {
        fm_select_all(false);
        int32_t first = -1;
        for (uint32_t i = 0; i < g_select_count; ++i) {
            int32_t v = fm_find_view_index(g_select_names[i]);
            if (v < 0) continue;
            fm_view_entry(v)->selected = 1u;
            if (first < 0) first = v;
        }
        if (first >= 0) { g.focus_index = first; g.anchor_index = first; g.ensure_visible = true; }
    }
    g_select_count = 0;
    fm_clipboard_refresh(true);
    ui_redraw();
}

static void job_begin(fm_job_op_t op, const char *dest_dir)
{
    memset(&g_job, 0, sizeof(g_job));
    g_job.op = op;
    snprintf(g_job.dest_dir, sizeof(g_job.dest_dir), "%s", dest_dir ? dest_dir : g.cwd);
    g_select_count = 0;
}

static void remember_select(const char *name)
{
    if (g_select_count < SELECT_AFTER_MAX)
        snprintf(g_select_names[g_select_count++], FM_NAME_MAX, "%s", name);
}

/* ------------------------------------------------------------ public */

bool fm_job_active(void) { return g_job.op != JOB_NONE; }
const fm_job_status_t *fm_job_status(void) { return &g_job; }

void fm_job_cancel(void)
{
    if (!fm_job_active()) return;
    g_job.cancel = true;
}

void fm_job_tick(void)
{
    if (!fm_job_active()) return;
    if (g_job.cancel) {
        file_copy_abort();
        while (g_sp) { --g_sp; free(g_stack[g_sp].src); free(g_stack[g_sp].dst); }
        job_finish();
        return;
    }
    uint64_t start = get_uptime_ms();
    do {
        if (g_fc.active) {
            (void)file_copy_step();
            continue;
        }
        if (g_sp == 0) { job_finish(); return; }
        work_t w = g_stack[--g_sp];
        run_one(&w);
        free(w.src);
        free(w.dst);
    } while (get_uptime_ms() - start < TICK_BUDGET_MS);
    ui_redraw();
}

typedef struct { uint32_t pushed; bool cut; } paste_ctx_t;

/* Collected first, then pushed in reverse so the first runs first. */
typedef struct { char src[FM_PATH_MAX]; char dst[FM_PATH_MAX]; bool is_dir; } paste_item_t;
static paste_item_t *g_paste_items;
static uint32_t      g_paste_n, g_paste_cap;
static uint32_t      g_paste_skipped;
static bool          g_paste_into_self;

static void paste_each(const char *src, void *user)
{
    paste_ctx_t *ctx = user;
    bool is_dir = false;
    if (!fm_path_exists(src, &is_dir)) { ++g_paste_skipped; return; }
    char parent[FM_PATH_MAX];
    fm_parent(src, parent, sizeof(parent));
    bool same_dir = strcmp(parent, g.cwd) == 0;
    if (ctx->cut && same_dir) { ++g_paste_skipped; return; }      /* nothing to move */
    if (is_dir && fm_is_inside(g.cwd, src)) { g_paste_into_self = true; return; }
    char name[FM_NAME_MAX];
    if (!fm_unique_name(g.cwd, fm_basename(src), same_dir, name, sizeof(name))) return;
    if (g_paste_n == g_paste_cap) {
        uint32_t cap = g_paste_cap ? g_paste_cap * 2u : 16u;
        paste_item_t *p = realloc(g_paste_items, (size_t)cap * sizeof(*p));
        if (!p) return;
        g_paste_items = p;
        g_paste_cap = cap;
    }
    paste_item_t *it = &g_paste_items[g_paste_n++];
    snprintf(it->src, sizeof(it->src), "%s", src);
    fm_join(g.cwd, name, it->dst, sizeof(it->dst));
    it->is_dir = is_dir;
    remember_select(name);
    ++ctx->pushed;
}

void fm_paste(void)
{
    if (fm_job_active()) { fm_status("別の操作が実行中です"); return; }
    if (!g.cwd_writable) { fm_status("このフォルダーには書き込めません (読み取り専用)"); return; }
    paste_ctx_t ctx = { 0, false };
    g_paste_n = 0;
    g_paste_skipped = 0;
    g_paste_into_self = false;
    g_select_count = 0;
    /* the mode is the first line, the paths follow: read the mode first */
    int mode = clipboard_read(NULL, NULL);
    if (mode < 0) { fm_status("クリップボードは空です"); return; }
    ctx.cut = mode == 1;
    job_begin(ctx.cut ? JOB_MOVE : JOB_COPY, g.cwd);
    g_select_count = 0;
    (void)clipboard_read(paste_each, &ctx);
    if (g_paste_into_self) {
        g_job.op = JOB_NONE;
        fm_status("移動先 (またはコピー先) のフォルダーは、元のフォルダーのサブフォルダーです");
        return;
    }
    if (ctx.pushed == 0) {
        g_job.op = JOB_NONE;
        fm_status(g_paste_skipped ? "同じ場所には移動できません" : "貼り付ける項目がありません");
        return;
    }
    for (uint32_t i = g_paste_n; i-- > 0;)
        (void)push(ctx.cut ? W_MOVE : W_COPY, g_paste_items[i].src, g_paste_items[i].dst,
                   g_paste_items[i].is_dir);
    g_clear_clipboard_after = ctx.cut;
    fm_job_tick();
}

void fm_delete_selection(void)
{
    if (fm_job_active()) { fm_status("別の操作が実行中です"); return; }
    job_begin(JOB_DELETE, g.cwd);
    for (uint32_t v = g.view_count; v-- > 0;) {
        const fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        char full[FM_PATH_MAX];
        fm_join(g.cwd, e->name, full, sizeof(full));
        (void)push(W_DELETE, full, NULL, e->is_dir != 0);
    }
    if (g_sp == 0) { g_job.op = JOB_NONE; return; }
    fm_job_tick();
}

/* A rename. A file goes through rename(); a folder has no rename in the
 * kernel, so it is moved piece by piece like a cut-and-paste. */
bool fm_move_one(const char *src, const char *dst, bool is_dir)
{
    if (!is_dir) return file_rename(src, dst) >= 0;
    if (fm_job_active()) { fm_status("別の操作が実行中です"); return false; }
    job_begin(JOB_MOVE, g.cwd);
    g_job.rename = true;
    remember_select(fm_basename(dst));
    if (!push(W_MOVE, src, dst, true)) { g_job.op = JOB_NONE; return false; }
    fm_job_tick();
    return true;
}
