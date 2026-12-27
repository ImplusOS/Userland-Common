#include "Language.h"
#include "FM.h"
#include "FM_Archive.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Clipboard.h"
#include "Http.h"
#include "Process.h"
#include "Session.h"

#define FILE_LIST_MAX    (64u * 1024u)
#define CHUNK            (256u * 1024u)
#define TICK_BUDGET_MS   24u
#define SELECT_AFTER_MAX 64u
#define UNDO_MAX         16u
#define HELPER_POLL_MS   100u
#define WAIT_NO_HANG     1

typedef enum { W_COPY = 0, W_MOVE, W_DELETE, W_RMDIR } work_type_t;

typedef struct {
    uint8_t type;
    uint8_t is_dir;
    char   *src;
    char   *dst;
} work_t;

static const char *clipboard_path(void)
{
    static char path[SESSION_PATH_MAX];
    if (path[0] == '\0') (void)session_runtime_path(CLIPBOARD_FILES_NAME, path, sizeof(path));
    return path;
}

static work_t   *g_stack;
static uint32_t  g_sp, g_cap;
static fm_job_status_t g_job;
static bool      g_clear_clipboard_after;
static char      g_select_names[SELECT_AFTER_MAX][FM_NAME_MAX];
static uint32_t  g_select_count;

static struct {
    bool     active;
    int32_t  in, out;
    uint64_t size, off;
    bool     remove_src;
    char     src[FM_PATH_MAX], dst[FM_PATH_MAX];
} g_fc;

static uint8_t *g_chunk;

typedef struct { char src[FM_PATH_MAX]; char dst[FM_PATH_MAX]; bool is_dir; } item_t;
static item_t  *g_items;
static uint32_t g_item_count, g_item_room;
static bool     g_item_undoable;

typedef struct { item_t *items; uint32_t count; char what[48]; } undo_t;
static undo_t   g_undo[UNDO_MAX];
static uint32_t g_undo_count;

static struct {
    int32_t  pid;
    bool     stopping;
    char     request[FM_PATH_MAX];
    char     target[FM_PATH_MAX];
    uint64_t polled_ms;
} g_helper;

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
    size_t cap = FILE_LIST_MAX, o = 0;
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
    if (n > 0 && write_small_file(clipboard_path(), buf, (uint32_t)o)) {
        bool text, png;
        (void)clipboard_offers(&text, &png);
        if (png) clipboard_clear();
        g.clip_cut = cut;
        g.clip_count = n;
        g.clip_picture = false;
        fm_status(cut ? TR("%u 個の項目を切り取りました") : TR("%u 個の項目をコピーしました"), n);
    }
    free(buf);
    g.clip_checked_ms = get_uptime_ms();
}

typedef void (*clip_each_t)(const char *path, void *user);

static int clipboard_read(clip_each_t each, void *user)
{
    uint32_t len = 0;
    char *buf = read_small_file(clipboard_path(), FILE_LIST_MAX, &len);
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
    bool text;
    (void)clipboard_offers(&text, &g.clip_picture);
    g.clip_picture = g.clip_picture && mode < 0;
}

static char    *g_cut_cache;
static uint64_t g_cut_cache_ms;

bool fm_clipboard_has_cut(const char *path)
{
    if (!g.clip_cut || g.clip_count == 0) return false;
    uint64_t now = get_uptime_ms();
    if (!g_cut_cache || now - g_cut_cache_ms > 1000u) {
        free(g_cut_cache);
        g_cut_cache = read_small_file(clipboard_path(), FILE_LIST_MAX, NULL);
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

static void file_list_clear(void)
{
    (void)file_unlink(clipboard_path());
    g.clip_count = 0;
    g.clip_cut = false;
    free(g_cut_cache);
    g_cut_cache = NULL;
}

static bool name_taken(const char *full)
{
    for (uint32_t i = 0; i < g_item_count; ++i)
        if (strcmp(g_items[i].dst, full) == 0) return true;
    return fm_path_exists(full, NULL);
}

bool fm_unique_name(const char *dir, const char *name, bool copy_suffix,
                    char *out, size_t cap)
{
    char full[FM_PATH_MAX];
    if (!copy_suffix) {
        fm_join(dir, name, full, sizeof(full));
        if (!name_taken(full)) { snprintf(out, cap, "%s", name); return true; }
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
            snprintf(cand, sizeof(cand), TR("%s - コピー%s"), stem, ext);
        else if (copy_suffix)
            snprintf(cand, sizeof(cand), TR("%s - コピー (%u)%s"), stem, i, ext);
        else
            snprintf(cand, sizeof(cand), "%s (%u)%s", stem, i + 1u, ext);
        if (strlen(cand) >= FM_LEAF_MAX) return false;
        fm_join(dir, cand, full, sizeof(full));
        if (!name_taken(full)) { snprintf(out, cap, "%s", cand); return true; }
    }
    return false;
}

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

static bool push_children(work_type_t type, const char *dir, const char *dst_dir)
{
    int32_t d = file_opendir(dir);
    if (d < 0) { job_error(TR("フォルダーを開けません"), dir); return false; }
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
    if (g_fc.in < 0) { job_error(TR("読み取れません"), src); return false; }
    int64_t end = file_seek(g_fc.in, 0, 2  );
    (void)file_seek(g_fc.in, 0, 0);
    g_fc.size = end > 0 ? (uint64_t)end : 0u;
    g_fc.out = file_creat(dst);
    if (g_fc.out < 0) g_fc.out = file_open(dst, 1);
    if (g_fc.out < 0) {
        file_close(g_fc.in);
        job_error(TR("作成できません"), dst);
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

static bool file_copy_step(void)
{
    if (!g_chunk) g_chunk = malloc(CHUNK);
    if (!g_chunk) { job_error(TR("メモリが足りません"), g_fc.src); file_copy_abort(); return false; }
    int64_t n = file_read(g_fc.in, g_chunk, CHUNK);
    if (n < 0) { job_error(TR("読み取りに失敗しました"), g_fc.src); file_copy_abort(); return false; }
    if (n > 0) {
        if (file_write(g_fc.out, g_chunk, (uint64_t)n) != n) {
            job_error(TR("書き込みに失敗しました (空き容量?)"), g_fc.dst);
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
    if (g_fc.remove_src && file_unlink(g_fc.src) < 0) job_error(TR("移動元を削除できません"), g_fc.src);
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
            job_error(TR("移動先が移動元のフォルダーの中です"), w->src);
            break;
        }
        if (move && file_rename(w->src, w->dst) >= 0) { ++g_job.items_done; break; }
        if (!w->is_dir) { (void)file_copy_start(w->src, w->dst, move); break; }
        bool exists_dir = false;
        if (file_mkdir(w->dst) < 0 && !(fm_path_exists(w->dst, &exists_dir) && exists_dir)) {
            job_error(TR("フォルダーを作成できません"), w->dst);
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
            if (file_unlink(w->src) < 0) job_error(TR("削除できません"), w->src);
            else ++g_job.items_done;
            break;
        } else {
            char *src = dup_str(w->src);
            if (src && push(W_RMDIR, src, NULL, true)) (void)push_children(W_DELETE, src, NULL);
            free(src);
        }
        break;
    case W_RMDIR:
        if (!dir_is_empty(w->src)) { job_error(TR("フォルダーが空になりませんでした"), w->src); break; }
        if (file_unlink(w->src) < 0) job_error(TR("フォルダーを削除できません"), w->src);
        else ++g_job.items_done;
        break;
    }
}

static void keep_undo(const char *what, const item_t *items, uint32_t count)
{
    if (count == 0) return;
    item_t *copy = malloc((size_t)count * sizeof(*copy));
    if (!copy) return;
    memcpy(copy, items, (size_t)count * sizeof(*copy));
    if (g_undo_count == UNDO_MAX) {
        free(g_undo[0].items);
        memmove(&g_undo[0], &g_undo[1], sizeof(g_undo[0]) * (UNDO_MAX - 1u));
        --g_undo_count;
    }
    undo_t *u = &g_undo[g_undo_count++];
    u->items = copy;
    u->count = count;
    snprintf(u->what, sizeof(u->what), "%s", what);
}

static void settle_items(const char *what)
{
    uint32_t kept = 0;
    for (uint32_t i = 0; i < g_item_count; ++i) {
        const item_t *it = &g_items[i];
        const bool left = it->src[0] && !fm_path_exists(it->src, NULL);
        const bool arrived = it->dst[0] && fm_path_exists(it->dst, NULL);
        const bool same = it->src[0] && it->dst[0] && strcasecmp(it->src, it->dst) == 0;
        if (left && fm_is_trashed(it->src)) fm_trash_forget(it->src);
        if (!arrived && fm_is_trashed(it->dst)) fm_trash_forget(it->dst);
        if (arrived && (left || same || !it->src[0]) && !fm_is_trashed(it->src))
            g_items[kept++] = *it;
    }
    if (g_item_undoable) keep_undo(what, g_items, kept);
    g_item_count = 0;
}

static void job_finish(void)
{
    const char *verb = g_job.verb;
    settle_items(verb);
    bool cancelled = g_job.cancel;
    if (cancelled) fm_status(TR("%sを取り消しました"), verb);
    else if (g_job.errors)
        fm_status(TR("%sを完了できませんでした (%u 件のエラー) — %s"), verb, g_job.errors,
                  g_job.first_error);
    else fm_status(TR("%sが完了しました"), verb);
    if (g_clear_clipboard_after && !cancelled && !g_job.errors) file_list_clear();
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

static void job_begin(fm_job_op_t op, const char *verb, const char *dest_dir)
{
    memset(&g_job, 0, sizeof(g_job));
    g_job.op = op;
    g_job.verb = verb;
    g_item_count = 0;
    g_item_undoable = true;
    snprintf(g_job.dest_dir, sizeof(g_job.dest_dir), "%s", dest_dir ? dest_dir : g.cwd);
    g_select_count = 0;
}

static void remember_select(const char *name)
{
    if (g_select_count < SELECT_AFTER_MAX)
        snprintf(g_select_names[g_select_count++], FM_NAME_MAX, "%s", name);
}

static bool add_item(const char *src, const char *dst, bool is_dir)
{
    if (g_item_count == g_item_room) {
        const uint32_t room = g_item_room ? g_item_room * 2u : 16u;
        item_t *more = realloc(g_items, (size_t)room * sizeof(*more));
        if (!more) { job_error(TR("メモリが足りません"), src); return false; }
        g_items = more;
        g_item_room = room;
    }
    item_t *it = &g_items[g_item_count++];
    snprintf(it->src, sizeof(it->src), "%s", src);
    snprintf(it->dst, sizeof(it->dst), "%s", dst);
    it->is_dir = is_dir;
    return true;
}

static bool can_start(void)
{
    if (!fm_job_active()) return true;
    fm_status(TR("別の操作が実行中です"));
    return false;
}

static void start_items(work_type_t type)
{
    for (uint32_t i = g_item_count; i-- > 0;) {
        item_t *it = &g_items[i];
        if (!push(type, it->src, it->dst[0] ? it->dst : NULL, it->is_dir))
            job_error(TR("メモリが足りません"), it->src);
        if (type == W_COPY) it->src[0] = '\0';
    }
    fm_job_tick();
}

static void helper_clean(void)
{
    char progress[FM_PATH_MAX], next[FM_PATH_MAX + 8];
    archive_progress_path(g_helper.request, progress, sizeof(progress));
    snprintf(next, sizeof(next), "%s.new", progress);
    (void)file_unlink(progress);
    (void)file_unlink(next);
    (void)file_unlink(g_helper.request);
    g_helper.pid = 0;
}

static void helper_tick(void)
{
    const uint64_t now = get_uptime_ms();
    if (now - g_helper.polled_ms < HELPER_POLL_MS) return;
    g_helper.polled_ms = now;
    if (g_job.cancel && !g_helper.stopping) {
        g_helper.stopping = true;
        (void)process_kill(g_helper.pid);
    }
    int32_t status = 0;
    const bool gone = process_waitpid(g_helper.pid, &status, WAIT_NO_HANG) != 0;
    archive_progress_t p;
    const bool told = archive_read_progress(g_helper.request, &p);
    if (told) {
        g_job.items_done = p.items;
        g_job.bytes_done = p.bytes;
        snprintf(g_job.current, sizeof(g_job.current), "%s", p.current);
    }
    ui_redraw();
    if (!gone) return;
    helper_clean();
    if (g_helper.stopping) {
        bool is_dir = false;
        if (fm_path_exists(g_helper.target, &is_dir)) {
            g_job.cancel = false;
            g_job.op = JOB_DELETE;
            g_job.verb = TR("途中のファイルの削除");
            g_item_count = 0;
            (void)push(W_DELETE, g_helper.target, NULL, is_dir);
        }
        return;
    }
    if (!told || !p.finished) job_error(TR("処理が途中で終わりました"), g_helper.target);
    else if (p.error[0]) {
        ++g_job.errors;
        snprintf(g_job.first_error, sizeof(g_job.first_error), "%s", TR(p.error));
    }
}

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
    if (g_helper.pid > 0) { helper_tick(); return; }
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

static uint32_t g_paste_skipped;
static bool     g_paste_into_self;

static void paste_each(const char *src, void *user)
{
    paste_ctx_t *ctx = user;
    bool is_dir = false;
    if (!fm_path_exists(src, &is_dir)) { ++g_paste_skipped; return; }
    char parent[FM_PATH_MAX];
    fm_parent(src, parent, sizeof(parent));
    bool same_dir = strcmp(parent, g.cwd) == 0;
    if (ctx->cut && same_dir) { ++g_paste_skipped; return; }
    if (is_dir && fm_is_inside(g.cwd, src)) { g_paste_into_self = true; return; }
    char name[FM_NAME_MAX];
    if (!fm_unique_name(g.cwd, fm_basename(src), same_dir, name, sizeof(name))) return;
    char dst[FM_PATH_MAX];
    fm_join(g.cwd, name, dst, sizeof(dst));
    if (!add_item(src, dst, is_dir)) return;
    remember_select(name);
    ++ctx->pushed;
}

static bool paste_picture(void)
{
    size_t size = 0u;
    char name[FM_NAME_MAX], full[FM_PATH_MAX];
    uint8_t *png = clipboard_get_png(&size);
    if (!png) return false;
    if (fm_unique_name(g.cwd, TR("画像.png"), false, name, sizeof(name))) {
        fm_join(g.cwd, name, full, sizeof(full));
        const int32_t fd = file_creat(full);
        size_t done = 0u;
        while (fd >= 0 && done < size) {
            const int64_t n = file_write(fd, png + done, size - done);
            if (n <= 0) break;
            done += (size_t)n;
        }
        if (fd >= 0) file_close(fd);
        if (done == size) {
            fm_remember_created(full);
        } else {
            if (fd >= 0) (void)file_unlink(full);
            fm_status(TR("ファイルを作成できませんでした"));
        }
        (void)fm_relist(true);
        const int32_t v = fm_find_view_index(name);
        if (v >= 0) fm_select_only(v);
    }
    free(png);
    return true;
}

void fm_paste(void)
{
    if (!can_start()) return;
    if (!g.cwd_writable) { fm_status(TR("このフォルダーには書き込めません (読み取り専用)")); return; }
    paste_ctx_t ctx = { 0, false };
    g_paste_skipped = 0;
    g_paste_into_self = false;
    g_select_count = 0;

    int mode = clipboard_read(NULL, NULL);
    if (mode < 0 && paste_picture()) return;
    if (mode < 0) { fm_status(TR("クリップボードは空です")); return; }
    ctx.cut = mode == 1;
    job_begin(ctx.cut ? JOB_MOVE : JOB_COPY, ctx.cut ? TR("移動") : TR("コピー"), g.cwd);
    g_select_count = 0;
    (void)clipboard_read(paste_each, &ctx);
    if (g_paste_into_self) {
        g_job.op = JOB_NONE;
        fm_status(TR("移動先 (またはコピー先) のフォルダーは、元のフォルダーのサブフォルダーです"));
        return;
    }
    if (ctx.pushed == 0) {
        g_job.op = JOB_NONE;
        fm_status(g_paste_skipped ? TR("同じ場所には移動できません") : TR("貼り付ける項目がありません"));
        return;
    }
    g_clear_clipboard_after = ctx.cut;
    start_items(ctx.cut ? W_MOVE : W_COPY);
}

typedef bool (*selected_each_t)(const char *path, bool is_dir);

static void each_selected(selected_each_t each)
{
    for (uint32_t v = 0; v < g.view_count; ++v) {
        const fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        char full[FM_PATH_MAX];
        fm_join(g.cwd, e->name, full, sizeof(full));
        if (!each(full, e->is_dir != 0)) return;
    }
}

static bool delete_one(const char *path, bool is_dir)
{
    return add_item(path, "", is_dir);
}

static bool trash_would_leak(const char *path)
{
    return fm_remote_holds(path) || fm_on_encrypted_volume(path);
}

static bool g_selection_leaks;

static bool look_for_leak(const char *path, bool is_dir)
{
    (void)is_dir;
    g_selection_leaks = g_selection_leaks || trash_would_leak(path);
    return true;
}

static bool selection_would_leak(void)
{
    g_selection_leaks = trash_would_leak(g.cwd);
    each_selected(look_for_leak);
    return g_selection_leaks;
}

static bool trash_one(const char *path, bool is_dir)
{
    char trashed[FM_PATH_MAX];
    if (fm_trash_reserve(path, trashed, sizeof(trashed))) return add_item(path, trashed, is_dir);
    job_error(TR("ごみ箱に入れられません"), path);
    return true;
}

bool fm_delete_selection(bool forever)
{
    if (!can_start()) return true;
    if (!forever && (selection_would_leak() || !fm_trash_prepare())) return false;
    job_begin(forever ? JOB_DELETE : JOB_MOVE, forever ? TR("削除") : TR("ごみ箱への移動"), g.cwd);
    each_selected(forever ? delete_one : trash_one);
    start_items(forever ? W_DELETE : W_MOVE);
    return true;
}

static bool restore_one(const char *path, bool is_dir)
{
    char origin[FM_PATH_MAX], parent[FM_PATH_MAX], name[FM_NAME_MAX], target[FM_PATH_MAX];
    if (!fm_trash_origin(path, origin, sizeof(origin))) {
        job_error(TR("元の場所が分かりません"), path);
        return true;
    }
    fm_parent(origin, parent, sizeof(parent));
    if (!fm_make_folders(parent) ||
        !fm_unique_name(parent, fm_basename(origin), false, name, sizeof(name))) {
        job_error(TR("元の場所に戻せません"), path);
        return true;
    }
    fm_join(parent, name, target, sizeof(target));
    return add_item(path, target, is_dir);
}

void fm_restore_selection(void)
{
    if (!can_start()) return;
    job_begin(JOB_MOVE, TR("元の場所への移動"), g.cwd);
    each_selected(restore_one);
    start_items(W_MOVE);
}

void fm_empty_trash(void)
{
    if (!can_start()) return;
    job_begin(JOB_DELETE, TR("ごみ箱を空にする操作"), g.cwd);
    (void)push_children(W_DELETE, fm_trash_records(), NULL);
    (void)push_children(W_DELETE, fm_trash_folder(), NULL);
    fm_job_tick();
}

bool fm_can_undo(void) { return g_undo_count != 0; }

const char *fm_undo_label(void)
{
    static char label[96];
    if (g_undo_count == 0) return TR("元に戻す");
    snprintf(label, sizeof(label), TR("元に戻す: %s"), g_undo[g_undo_count - 1u].what);
    return label;
}

void fm_remember_created(const char *path)
{
    item_t it;
    memset(&it, 0, sizeof(it));
    snprintf(it.dst, sizeof(it.dst), "%s", path);
    keep_undo(TR("作成"), &it, 1);
}

static void undo_one(const item_t *it)
{
    char target[FM_PATH_MAX], parent[FM_PATH_MAX];
    bool is_dir = false;
    if (!fm_path_exists(it->dst, &is_dir)) {
        job_error(TR("見つかりません"), it->dst);
        return;
    }
    if (!it->src[0]) {
        if (fm_is_trashed(it->dst)) return;
        if (trash_would_leak(it->dst))
            job_error(TR("暗号化した場所やサーバーの項目はごみ箱に入れられません"), it->dst);
        else if (!fm_trash_prepare() || !fm_trash_reserve(it->dst, target, sizeof(target)))
            job_error(TR("ごみ箱に入れられません"), it->dst);
        else
            (void)add_item(it->dst, target, is_dir);
        return;
    }
    if (fm_path_exists(it->src, NULL) && strcasecmp(it->src, it->dst) != 0) {
        job_error(TR("同じ名前の項目が既にあります"), it->src);
        return;
    }
    fm_parent(it->src, parent, sizeof(parent));
    if (!fm_make_folders(parent)) job_error(TR("元のフォルダーを作成できません"), parent);
    else if (add_item(it->dst, it->src, is_dir)) remember_select(fm_basename(it->src));
}

void fm_undo(void)
{
    if (!can_start()) return;
    if (g_undo_count == 0) { fm_status(TR("元に戻せる操作はありません")); return; }
    const undo_t u = g_undo[--g_undo_count];
    static char verb[96];
    snprintf(verb, sizeof(verb), TR("%sの取り消し"), u.what);
    job_begin(JOB_MOVE, verb, g.cwd);
    g_item_undoable = false;
    for (uint32_t i = u.count; i-- > 0;) undo_one(&u.items[i]);
    free(u.items);
    start_items(W_MOVE);
}

bool fm_move_one(const char *src, const char *dst, bool is_dir)
{
    if (!can_start()) return false;
    char parent[FM_PATH_MAX];
    fm_parent(dst, parent, sizeof(parent));
    job_begin(JOB_MOVE, TR("名前の変更"), parent);
    remember_select(fm_basename(dst));
    if (!add_item(src, dst, is_dir)) { g_job.op = JOB_NONE; return false; }
    start_items(W_MOVE);
    return true;
}

static bool helper_start(const char *op, const char *archive, const char *folder,
                         const char *names, const char *target)
{
    const size_t size = strlen(op) + strlen(archive) + strlen(folder) + strlen(names) + 8u;
    char *text = malloc(size);
    if (!text) return false;
    const int n = snprintf(text, size, "%s\n%s\n%s\n%s", op, archive, folder, names);
    memset(&g_helper, 0, sizeof(g_helper));
    char name[64];
    snprintf(name, sizeof(name), "files.%d.%llu",
             process_get_current_pid(), (unsigned long long)get_uptime_ms());
    if (!session_runtime_path(name, g_helper.request, sizeof(g_helper.request))) {
        free(text);
        return false;
    }
    snprintf(g_helper.target, sizeof(g_helper.target), "%s", target);
    char argument[FM_PATH_MAX + 32];
    snprintf(argument, sizeof(argument), ARCHIVE_OPTION "%s", g_helper.request);
    const bool written = write_small_file(g_helper.request, text, (uint32_t)n);
    free(text);
    g_helper.pid = written ? process_spawn_with_arg(FM_SELF, argument) : -1;
    if (g_helper.pid > 0) return true;
    helper_clean();
    return false;
}

static void helper_job(fm_job_op_t op, const char *verb, const char *archive, const char *folder,
                       const char *names, const char *target)
{
    job_begin(op, verb, g.cwd);
    if (!add_item("", target, op == JOB_UNZIP) ||
        !helper_start(op == JOB_ZIP ? "zip" : op == JOB_UNZIP ? "unzip" : "download",
                      archive, folder, names, target)) {
        g_job.op = JOB_NONE;
        g_item_count = 0;
        fm_status(TR("%sを開始できませんでした"), verb);
        return;
    }
    remember_select(fm_basename(target));
    ui_redraw();
}

static void without_extension(const char *name, bool is_dir, char *out, size_t cap)
{
    snprintf(out, cap, "%s", name);
    char *dot = is_dir ? NULL : strrchr(out, '.');
    if (dot && dot != out) *dot = '\0';
}

void fm_compress_selection(void)
{
    if (!can_start()) return;
    size_t room = 1;
    const fm_entry_t *first = NULL;
    for (uint32_t v = 0; v < g.view_count; ++v) {
        const fm_entry_t *e = &g.entries[g.view[v]];
        if (!e->selected) continue;
        if (!first) first = e;
        room += strlen(e->name) + 1;
    }
    if (!first) return;
    char *names = malloc(room);
    if (!names) { fm_status(TR("メモリが足りません")); return; }
    size_t o = 0;
    for (uint32_t v = 0; v < g.view_count; ++v) {
        const fm_entry_t *e = &g.entries[g.view[v]];
        if (e->selected) o += (size_t)snprintf(names + o, room - o, "%s\n", e->name);
    }
    char stem[FM_NAME_MAX], wanted[FM_NAME_MAX + 8], name[FM_NAME_MAX], archive[FM_PATH_MAX];
    without_extension(fm_basename(first->name), first->is_dir != 0, stem, sizeof(stem));
    snprintf(wanted, sizeof(wanted), "%s.zip", stem);
    if (fm_unique_name(g.cwd, wanted, false, name, sizeof(name))) {
        fm_join(g.cwd, name, archive, sizeof(archive));
        helper_job(JOB_ZIP, TR("圧縮"), archive, g.cwd, names, archive);
    }
    free(names);
}

void fm_extract(const char *archive)
{
    if (!can_start()) return;
    if (!g.cwd_writable) { fm_status(TR("このフォルダーには展開できません (読み取り専用)")); return; }
    char stem[FM_NAME_MAX], name[FM_NAME_MAX], folder[FM_PATH_MAX];
    without_extension(fm_basename(archive), false, stem, sizeof(stem));
    if (!fm_unique_name(g.cwd, stem, false, name, sizeof(name))) return;
    fm_join(g.cwd, name, folder, sizeof(folder));
    helper_job(JOB_UNZIP, TR("展開"), archive, folder, "", folder);
}

bool fm_download(const char *url)
{
    char wanted[FM_NAME_MAX], name[FM_NAME_MAX], path[FM_PATH_MAX];
    if (!http_url_valid(url)) return false;
    if (!can_start()) return true;
    http_file_name(url, wanted, sizeof(wanted));
    if (!fm_unique_name(g.cwd, wanted, false, name, sizeof(name))) return true;
    fm_join(g.cwd, name, path, sizeof(path));
    helper_job(JOB_DOWNLOAD, TR("受信"), url, path, "", path);
    return true;
}
