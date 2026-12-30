#include "WM_DesktopItems.h"

#include "../Core/WM_Assets.h"
#include "../../../../Userland/API/Source/File.h"
#include "../../../../Userland/API/Source/Language.h"
#include "../../../../Userland/API/Source/Process.h"
#include "../../../../Userland/API/Source/Session.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define SHARED_LIST   "/var/System/desktop.icons"
#define SHIPPED_LIST  "/Userland/com.ImplusOS.windowmanager/Resource/Apps/desktop.icons"
#define LAYOUT_DIR    ".config/implusos"
#define LAYOUT_FILE   "/desktop.layout"
#define TEXT_MAX      (128u * 1024u)
#define CHOICES_MAX   64u
#define KEY_MAX       (WM_APP_PATH_MAX + WM_APP_ARG_MAX + 8u)
#define COLUMNS_MAX   128u
#define ROWS_MAX      64u
#define TRASH_KEY     "trash"

typedef struct {
    bool hidden;
    char key[KEY_MAX];
} choice_t;

static wm_desktop_item_t g_items[WM_DESKTOP_ITEMS_MAX];
static uint32_t          g_count;
static choice_t          g_choices[CHOICES_MAX];
static uint32_t          g_choice_count;
static bool              g_placed_by_user;
static uint64_t          g_listing;
static uint32_t          g_columns, g_rows;
static char              g_folder[WM_DESKTOP_PATH_MAX];
static char              g_trash[WM_DESKTOP_PATH_MAX];

static char *read_text(const char *path)
{
    file_stat_t info;
    if (file_stat(path, &info) < 0 || !info.exists || info.is_dir || info.size == 0u ||
        info.size > TEXT_MAX) return NULL;
    const int32_t fd = file_open(path, 0);
    if (fd < 0) return NULL;
    char *text = malloc((size_t)info.size + 1u);
    const int64_t got = text ? file_read(fd, text, info.size) : -1;
    file_close(fd);
    if (got <= 0) {
        free(text);
        return NULL;
    }
    text[got] = '\0';
    return text;
}

static char *next_line(char **cursor)
{
    char *line = *cursor;
    if (*line == '\0') return NULL;
    char *end = strchr(line, '\n');
    *cursor = end ? end + 1 : line + strlen(line);
    if (end) *end = '\0';
    const size_t length = strlen(line);
    if (length != 0u && line[length - 1u] == '\r') line[length - 1u] = '\0';
    return line;
}

static char *cut_field(char **cursor)
{
    char *field = *cursor;
    char *bar = field ? strchr(field, '|') : NULL;
    *cursor = bar ? bar + 1 : NULL;
    if (bar) *bar = '\0';
    return field;
}

static bool layout_path(char *out, uint32_t capacity)
{
    char folder[WM_DESKTOP_PATH_MAX];
    if (!session_user_dir(LAYOUT_DIR, folder, sizeof(folder))) return false;
    const int length = snprintf(out, capacity, "%s%s", folder, LAYOUT_FILE);
    return length > 0 && (uint32_t)length < capacity;
}

static void app_key(char *out, size_t capacity, const char *path, const char *argument)
{
    snprintf(out, capacity, "app:%s|%s", path, argument ? argument : "");
}

static void key_of(const wm_desktop_item_t *item, char *out, size_t capacity)
{
    switch (item->kind) {
    case WM_DESKTOP_APP:   app_key(out, capacity, item->path, item->argument); break;
    case WM_DESKTOP_TRASH: snprintf(out, capacity, "%s", TRASH_KEY); break;
    default:               snprintf(out, capacity, "file:%s", item->name); break;
    }
}

static choice_t *choice_for(const char *key)
{
    for (uint32_t i = 0u; i < g_choice_count; ++i) {
        if (strcmp(g_choices[i].key, key) == 0) return &g_choices[i];
    }
    return NULL;
}

static bool is_hidden(const char *key)
{
    const choice_t *choice = choice_for(key);
    return choice && choice->hidden;
}

static void set_choice(const char *key, bool hidden)
{
    choice_t *choice = choice_for(key);
    if (!choice) {
        if (g_choice_count == CHOICES_MAX) return;
        choice = &g_choices[g_choice_count++];
        snprintf(choice->key, sizeof(choice->key), "%s", key);
    }
    choice->hidden = hidden;
}

static wm_desktop_item_t *new_item(wm_desktop_kind_t kind, const char *name, const char *path,
                                   const char *argument)
{
    if (g_count == WM_DESKTOP_ITEMS_MAX) return NULL;
    wm_desktop_item_t *item = &g_items[g_count++];
    memset(item, 0, sizeof(*item));
    item->kind = kind;
    item->appeared_ms = get_uptime_ms();
    item->column = item->row = WM_DESKTOP_NO_CELL;
    snprintf(item->name, sizeof(item->name), "%s", name ? name : "");
    snprintf(item->path, sizeof(item->path), "%s", path);
    snprintf(item->argument, sizeof(item->argument), "%s", argument ? argument : "");
    return item;
}

static int32_t find_app(const char *path, const char *argument)
{
    for (uint32_t i = 0u; i < g_count; ++i) {
        if (g_items[i].kind == WM_DESKTOP_APP && strcmp(g_items[i].path, path) == 0 &&
            strcmp(g_items[i].argument, argument ? argument : "") == 0) return (int32_t)i;
    }
    return -1;
}

static bool read_list(const wm_state_t *state, const char *path, bool only_installed)
{
    char *text = read_text(path);
    if (!text) return false;
    char *cursor = text;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        if (line[0] == '\0' || line[0] == '#') continue;
        char *label = strchr(line, '|') ? cut_field(&line) : NULL;
        const char *program = cut_field(&line);
        const char *argument = line;
        char key[KEY_MAX];
        app_key(key, sizeof(key), program, argument);
        if (program[0] == '\0' || is_hidden(key) || find_app(program, argument) >= 0) continue;
        if (only_installed && (!label || label[0] == '\0') &&
            wm_assets_find_app(&state->assets, program, argument) < 0) continue;
        (void)new_item(WM_DESKTOP_APP, label, program, argument);
    }
    free(text);
    return true;
}

static void add_chosen_apps(void)
{
    for (uint32_t i = 0u; i < g_choice_count; ++i) {
        if (g_choices[i].hidden || strncmp(g_choices[i].key, "app:", 4u) != 0) continue;
        char key[KEY_MAX];
        snprintf(key, sizeof(key), "%s", g_choices[i].key + 4);
        char *cursor = key;
        const char *path = cut_field(&cursor);
        if (find_app(path, cursor) < 0) (void)new_item(WM_DESKTOP_APP, "", path, cursor);
    }
}

static uint64_t hash_bytes(uint64_t hash, const void *data, size_t length)
{
    const uint8_t *bytes = data;
    for (size_t i = 0u; i < length; ++i) hash = (hash ^ bytes[i]) * 1099511628211ull;
    return hash;
}

static uint64_t walk_folder(void (*found)(const file_dirent_t *entry))
{
    uint64_t hash = 1469598103934665603ull;
    const int32_t folder = g_folder[0] ? file_opendir(g_folder) : -1;
    if (folder < 0) return 0u;
    file_dirent_t entry;
    while (file_readdir(folder, &entry) > 0) {
        entry.name[sizeof(entry.name) - 1u] = '\0';
        if (entry.name[0] == '\0' || entry.name[0] == '.') continue;
        hash += hash_bytes(entry.is_dir ? 7u : 3u, entry.name, strlen(entry.name));
        if (found) found(&entry);
    }
    file_closedir(folder);
    return hash;
}

static void add_file(const file_dirent_t *entry)
{
    char path[WM_DESKTOP_PATH_MAX];
    snprintf(path, sizeof(path), "%s/%s", g_folder, entry->name);
    wm_desktop_item_t *item = new_item(entry->is_dir ? WM_DESKTOP_FOLDER : WM_DESKTOP_FILE,
                                       entry->name, path, NULL);
    if (!item) return;
    item->file_kind = file_kind_of(entry->name, entry->is_dir != 0u);
    if (item->file_kind != FILE_KIND_DESKTOP) return;
    item->entry = malloc(sizeof(*item->entry));
    if (item->entry && !wm_assets_read_entry(path, item->entry)) {
        free(item->entry);
        item->entry = NULL;
    }
}

static int compare_items(const void *left, const void *right)
{
    const wm_desktop_item_t *a = left, *b = right;
    const bool a_file = wm_desktop_item_is_file(a), b_file = wm_desktop_item_is_file(b);
    if (!a_file || !b_file) return (int)a_file - (int)b_file;
    if (a->kind != b->kind) return (int)a->kind - (int)b->kind;
    return strcasecmp(a->name, b->name);
}

static void sort_files(void)
{
    uint32_t first = 0u;
    while (first < g_count && !wm_desktop_item_is_file(&g_items[first])) ++first;
    if (g_count > first + 1u)
        qsort(&g_items[first], g_count - first, sizeof(g_items[0]), compare_items);
}

static void read_layout(void)
{
    char path[WM_DESKTOP_PATH_MAX];
    g_choice_count = 0u;
    g_placed_by_user = false;
    char *text = layout_path(path, sizeof(path)) ? read_text(path) : NULL;
    if (!text) return;
    char *cursor = text;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        const char *verb = cut_field(&line);
        if (!line) continue;
        if (strcmp(verb, "at") == 0) g_placed_by_user = true;
        else if (strcmp(verb, "hide") == 0) set_choice(line, true);
        else if (strcmp(verb, "add") == 0) set_choice(line, false);
    }
    free(text);
}

static void read_places(void)
{
    char path[WM_DESKTOP_PATH_MAX];
    char *text = layout_path(path, sizeof(path)) ? read_text(path) : NULL;
    if (!text) return;
    char *cursor = text;
    for (char *line = next_line(&cursor); line; line = next_line(&cursor)) {
        if (strcmp(cut_field(&line), "at") != 0 || !line) continue;
        const char *column = cut_field(&line);
        const char *row = line ? cut_field(&line) : NULL;
        if (!row || !line) continue;
        for (uint32_t i = 0u; i < g_count; ++i) {
            char key[KEY_MAX];
            key_of(&g_items[i], key, sizeof(key));
            if (strcmp(key, line) != 0) continue;
            g_items[i].column = atoi(column);
            g_items[i].row = atoi(row);
        }
    }
    free(text);
}

static void write_layout(void)
{
    char path[WM_DESKTOP_PATH_MAX], part[WM_DESKTOP_PATH_MAX + 32u], line[KEY_MAX + 40u];
    if (!layout_path(path, sizeof(path))) return;
    snprintf(part, sizeof(part), "%s.new", path);
    const int32_t fd = file_creat(part);
    if (fd < 0) return;
    bool good = true;
    for (uint32_t i = 0u; i < g_choice_count; ++i) {
        const int length = snprintf(line, sizeof(line), "%s|%s\n",
                                    g_choices[i].hidden ? "hide" : "add", g_choices[i].key);
        good = good && file_write(fd, line, (uint64_t)length) == length;
    }
    for (uint32_t i = 0u; g_placed_by_user && i < g_count; ++i) {
        if (g_items[i].column < 0) continue;
        char key[KEY_MAX];
        key_of(&g_items[i], key, sizeof(key));
        const int length = snprintf(line, sizeof(line), "at|%d|%d|%s\n",
                                    (int)g_items[i].column, (int)g_items[i].row, key);
        good = good && file_write(fd, line, (uint64_t)length) == length;
    }
    file_close(fd);
    if (!good || file_rename(part, path) < 0) (void)file_unlink(part);
}

static void find_folders(void)
{
    if (g_folder[0]) return;
    if (!session_user_dir("Desktop", g_folder, sizeof(g_folder))) g_folder[0] = '\0';
    if (!session_user_dir(".local/share/Trash/files", g_trash, sizeof(g_trash)))
        g_trash[0] = '\0';
}

static wm_desktop_item_t *copy_before(uint32_t *count)
{
    *count = g_count;
    if (g_count == 0u) return NULL;
    wm_desktop_item_t *before = malloc(g_count * sizeof(*before));
    if (before) memcpy(before, g_items, g_count * sizeof(*before));
    return before;
}

static void keep_state(const wm_desktop_item_t *before, uint32_t count)
{
    for (uint32_t i = 0u; i < g_count; ++i) {
        for (uint32_t j = 0u; j < count; ++j) {
            if (before[j].kind != g_items[i].kind ||
                strcmp(before[j].path, g_items[i].path) != 0 ||
                strcmp(before[j].argument, g_items[i].argument) != 0) continue;
            g_items[i].column = before[j].column;
            g_items[i].row = before[j].row;
            g_items[i].selected = before[j].selected;
            g_items[i].appeared_ms = before[j].appeared_ms;
            break;
        }
    }
}

void wm_desktop_items_load(const wm_state_t *state)
{
    uint32_t count;
    find_folders();
    wm_desktop_item_t *before = copy_before(&count);
    for (uint32_t i = 0u; i < g_count; ++i) {
        if (!g_items[i].entry) continue;
        free(g_items[i].entry->icon_pixels);
        free(g_items[i].entry);
    }
    g_count = 0u;
    read_layout();
    if (!read_list(state, SHARED_LIST, false)) (void)read_list(state, SHIPPED_LIST, true);
    add_chosen_apps();
    if (g_trash[0] && !is_hidden(TRASH_KEY)) (void)new_item(WM_DESKTOP_TRASH, "", g_trash, NULL);
    g_listing = walk_folder(add_file);
    sort_files();
    if (before) keep_state(before, count);
    else read_places();
    free(before);
    (void)wm_desktop_items_fit(g_columns, g_rows);
}

bool wm_desktop_items_changed(void)
{
    return walk_folder(NULL) != g_listing;
}

uint32_t wm_desktop_items_count(void)
{
    return g_count;
}

wm_desktop_item_t *wm_desktop_items_at(uint32_t index)
{
    return index < g_count ? &g_items[index] : NULL;
}

int32_t wm_desktop_items_find(const char *path)
{
    for (uint32_t i = 0u; i < g_count; ++i) {
        if (strcmp(g_items[i].path, path) == 0) return (int32_t)i;
    }
    return -1;
}

static uint8_t g_taken[COLUMNS_MAX][ROWS_MAX];

static bool in_grid(int32_t column, int32_t row)
{
    return column >= 0 && row >= 0 && column < (int32_t)g_columns && row < (int32_t)g_rows;
}

static bool take(wm_desktop_item_t *item, int32_t column, int32_t row)
{
    if (!in_grid(column, row) || g_taken[column][row]) return false;
    g_taken[column][row] = 1u;
    item->column = column;
    item->row = row;
    return true;
}

static bool take_first_free(wm_desktop_item_t *item)
{
    for (int32_t column = 0; column < (int32_t)g_columns; ++column) {
        for (int32_t row = 0; row < (int32_t)g_rows; ++row) {
            if (take(item, column, row)) return true;
        }
    }
    item->column = item->row = WM_DESKTOP_NO_CELL;
    return false;
}

static bool take_nearest(wm_desktop_item_t *item, int32_t column, int32_t row)
{
    if (take(item, column, row)) return true;
    const int32_t reach = (int32_t)(g_columns + g_rows);
    for (int32_t ring = 1; ring <= reach; ++ring) {
        for (int32_t dx = -ring; dx <= ring; ++dx) {
            const int32_t dy = ring - (dx < 0 ? -dx : dx);
            if (take(item, column + dx, row + dy) || take(item, column + dx, row - dy))
                return true;
        }
    }
    return take_first_free(item);
}

bool wm_desktop_items_fit(uint32_t columns, uint32_t rows)
{
    if (columns == 0u || rows == 0u) return false;
    g_columns = wm_min_u32(columns, COLUMNS_MAX);
    g_rows = wm_min_u32(rows, ROWS_MAX);
    memset(g_taken, 0, sizeof(g_taken));
    bool settled[WM_DESKTOP_ITEMS_MAX];
    for (uint32_t i = 0u; i < g_count; ++i)
        settled[i] = take(&g_items[i], g_items[i].column, g_items[i].row);
    for (uint32_t i = 0u; i < g_count; ++i)
        if (!settled[i]) (void)take_first_free(&g_items[i]);
    return true;
}

int32_t wm_desktop_items_in_cell(int32_t column, int32_t row)
{
    for (uint32_t i = 0u; i < g_count; ++i) {
        if (g_items[i].column == column && g_items[i].row == row && column >= 0)
            return (int32_t)i;
    }
    return -1;
}

void wm_desktop_items_move_selected(int32_t columns, int32_t rows)
{
    memset(g_taken, 0, sizeof(g_taken));
    for (uint32_t i = 0u; i < g_count; ++i)
        if (!g_items[i].selected) (void)take(&g_items[i], g_items[i].column, g_items[i].row);
    for (uint32_t i = 0u; i < g_count; ++i) {
        if (!g_items[i].selected) continue;
        (void)take_nearest(&g_items[i], g_items[i].column + columns, g_items[i].row + rows);
    }
    g_placed_by_user = true;
    write_layout();
}

void wm_desktop_items_arrange(void)
{
    for (uint32_t i = 0u; i < g_count; ++i)
        g_items[i].column = g_items[i].row = WM_DESKTOP_NO_CELL;
    (void)wm_desktop_items_fit(g_columns, g_rows);
    g_placed_by_user = false;
    write_layout();
}

bool wm_desktop_item_is_file(const wm_desktop_item_t *item)
{
    return item->kind == WM_DESKTOP_FOLDER || item->kind == WM_DESKTOP_FILE;
}

const wm_launcher_app_t *wm_desktop_item_app(const wm_state_t *state,
                                             const wm_desktop_item_t *item)
{
    if (item->entry) return item->entry;
    if (item->kind != WM_DESKTOP_APP) return NULL;
    const int32_t index = wm_assets_find_app(&state->assets, item->path, item->argument);
    return index >= 0 ? &state->assets.apps[index] : NULL;
}

const char *wm_desktop_item_label(const wm_state_t *state, const wm_desktop_item_t *item)
{
    if (item->kind == WM_DESKTOP_TRASH) return TR("ごみ箱");
    if (item->name[0] && !item->entry) return TR(item->name);
    const wm_launcher_app_t *app = wm_desktop_item_app(state, item);
    return app ? TR(app->name) : item->path;
}

const char *wm_desktop_folder(void)
{
    return g_folder;
}

const char *wm_desktop_trash_folder(void)
{
    return g_trash;
}

bool wm_desktop_has_app(const wm_launcher_app_t *app)
{
    return find_app(app->path, app->argument) >= 0;
}

static void choose_app(const wm_state_t *state, const char *path, const char *argument, bool hidden)
{
    char key[KEY_MAX];
    if (path) app_key(key, sizeof(key), path, argument);
    else snprintf(key, sizeof(key), "%s", TRASH_KEY);
    set_choice(key, hidden);
    write_layout();
    wm_desktop_items_load(state);
}

void wm_desktop_add_app(const wm_state_t *state, const wm_launcher_app_t *app)
{
    choose_app(state, app->path, app->argument, false);
}

void wm_desktop_remove_app(const wm_state_t *state, const char *path, const char *argument)
{
    choose_app(state, path, argument, true);
}

bool wm_desktop_any_hidden(void)
{
    for (uint32_t i = 0u; i < g_choice_count; ++i)
        if (g_choices[i].hidden) return true;
    return false;
}

void wm_desktop_show_hidden(const wm_state_t *state)
{
    uint32_t kept = 0u;
    for (uint32_t i = 0u; i < g_choice_count; ++i)
        if (!g_choices[i].hidden) g_choices[kept++] = g_choices[i];
    g_choice_count = kept;
    write_layout();
    wm_desktop_items_load(state);
}
