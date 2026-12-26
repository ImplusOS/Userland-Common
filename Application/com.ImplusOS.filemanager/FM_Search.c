#include "FM.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "Process.h"

#define START_DELAY_MS  250u
#define SHOW_MS         250u
#define BUDGET_MS       8u
#define FOUND_MAX       2000u
#define DEPTH_MAX       32u

static char   **g_folders;
static uint32_t g_folder_head, g_folder_count, g_folder_room;
static int32_t  g_dir = -1;
static char     g_here[FM_PATH_MAX];
static char     g_query[FM_EDIT_MAX];
static char     g_root[FM_PATH_MAX];
static bool     g_active, g_limited, g_fresh;
static uint32_t g_found;
static uint64_t g_start_ms, g_shown_ms;

bool fm_search_active(void) { return g_active; }
bool fm_search_limited(void) { return g_limited; }

static bool add_folder(const char *relative)
{
    if (g_folder_count == g_folder_room) {
        const uint32_t room = g_folder_room ? g_folder_room * 2u : 64u;
        char **more = realloc(g_folders, (size_t)room * sizeof(*more));
        if (!more) return false;
        g_folders = more;
        g_folder_room = room;
    }
    const size_t size = strlen(relative) + 1;
    char *copy = malloc(size);
    if (!copy) return false;
    memcpy(copy, relative, size);
    g_folders[g_folder_count++] = copy;
    return true;
}

static void stop(void)
{
    if (g_dir >= 0) file_closedir(g_dir);
    g_dir = -1;
    while (g_folder_head < g_folder_count) free(g_folders[g_folder_head++]);
    g_folder_head = g_folder_count = 0;
    g_active = false;
}

static void restart(void)
{
    stop();
    snprintf(g_query, sizeof(g_query), "%s", g.search.buf);
    snprintf(g_root, sizeof(g_root), "%s", g.cwd);
    g.search_stale = false;
    g_limited = false;
    g_fresh = false;
    g_found = 0;
    fm_drop_deep();
    fm_refresh_view();
    if (!g_query[0] || !g.cwd_ok) return;
    g_active = add_folder("");
    g_start_ms = get_uptime_ms() + START_DELAY_MS;
}

static bool may_enter(const char *relative)
{
    char full[FM_PATH_MAX];
    file_info_t info;
    uint32_t depth = 0;
    for (const char *p = relative; *p; ++p) depth += *p == '/';
    if (depth >= DEPTH_MAX || strlen(g_root) + strlen(relative) + 2u > sizeof(full)) return false;
    fm_join(g_root, relative, full, sizeof(full));
    if (strcmp(full, "/proc") == 0 || strcmp(full, "/sys") == 0 || strcmp(full, "/dev") == 0)
        return false;
    return file_get_info(full, &info, 0) < 0 || (info.flags & FILE_INFO_SYMLINK) == 0u;
}

static bool step(void)
{
    char path[FM_PATH_MAX];
    if (g_dir < 0) {
        if (g_folder_head == g_folder_count) return false;
        char *next = g_folders[g_folder_head++];
        snprintf(g_here, sizeof(g_here), "%s", next);
        free(next);
        if (g_here[0]) fm_join(g_root, g_here, path, sizeof(path));
        else snprintf(path, sizeof(path), "%s", g_root);
        g_dir = file_opendir(path);
        return true;
    }
    file_dirent_t entry;
    if (file_readdir(g_dir, &entry) <= 0) {
        file_closedir(g_dir);
        g_dir = -1;
        return true;
    }
    entry.name[sizeof(entry.name) - 1] = '\0';
    if (!entry.name[0] || strcmp(entry.name, ".") == 0 || strcmp(entry.name, "..") == 0 ||
        (entry.name[0] == '.' && !g.show_hidden)) return true;
    const int n = snprintf(path, sizeof(path), "%s%s%s", g_here, g_here[0] ? "/" : "", entry.name);
    if (n < 0 || strlen(g_root) + (size_t)n + 2u > sizeof(path)) return true;
    if (g_here[0] && fm_contains_ci(entry.name, g_query)) {
        if (g_found == FOUND_MAX || !fm_add_deep(path, &entry)) {
            g_limited = true;
            return false;
        }
        ++g_found;
        g_fresh = true;
    }
    if (entry.is_dir && may_enter(path)) (void)add_folder(path);
    return true;
}

void fm_search_tick(void)
{
    if (g.search_stale || strcmp(g_query, g.search.buf) != 0 || strcmp(g_root, g.cwd) != 0) {
        restart();
        ui_redraw();
    }
    const uint64_t start = get_uptime_ms();
    if (!g_active || start < g_start_ms || fm_job_active()) return;
    while (g_active && get_uptime_ms() - start < BUDGET_MS)
        if (!step()) stop();
    if (!g_active || (g_fresh && get_uptime_ms() - g_shown_ms >= SHOW_MS)) {
        g_shown_ms = get_uptime_ms();
        g_fresh = false;
        fm_refresh_view();
        ui_redraw();
    }
}
