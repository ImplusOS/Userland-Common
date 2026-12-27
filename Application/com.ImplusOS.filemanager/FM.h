#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "UI.h"
#include "File.h"

#define FM_PATH_MAX    512
#define FM_NAME_MAX    512
#define FM_LEAF_MAX    256
#define FM_HIST_MAX    64
#define FM_MAX_HOT     700
#define FM_EDIT_MAX    FM_PATH_MAX

#define FM_TOP_H       52
#define FM_CMD_H       48
#define FM_STATUS_H    30
#define FM_NAV_W       212
#define FM_PREVIEW_W   300
#define FM_LIST_MIN_W  300
#define FM_ROW_H       30
#define FM_HEAD_H      34
#define FM_TILE_W      112
#define FM_TILE_H      112
#define FM_SCROLLBAR_W 10

#define FM_WINE_LAUNCHER  "/Userland/Wine/Wine.ELF"
#define FM_LINUX_HOST     "/Userland/com.ImplusOS.linuxapp/com.ImplusOS.linuxapp.ELF"
#define FM_SELF           "/Userland/com.ImplusOS.filemanager/com.ImplusOS.filemanager.ELF"

typedef enum {
    KIND_FOLDER = 0,
    KIND_FILE,
    KIND_TEXT,
    KIND_IMAGE,
    KIND_WIN_EXE,
    KIND_WIN_MSI,
    KIND_WIN_BATCH,
    KIND_NATIVE_APP,
    KIND_ARCHIVE,
    KIND_AUDIO,
    KIND_VIDEO,
    KIND_DESKTOP,
    KIND_DOCUMENT,
    KIND_COUNT
} fm_kind_t;

typedef struct {
    char     name[FM_NAME_MAX];
    uint64_t size;
    int64_t  mtime;
    uint8_t  is_dir;
    uint8_t  is_link;
    uint8_t  kind;
    uint8_t  selected;
    uint8_t  hidden;
    uint8_t  info_ok;
    uint8_t  shown;
    uint8_t  deep;
} fm_entry_t;

typedef enum { VIEW_DETAILS = 0, VIEW_ICONS } fm_view_t;
typedef enum { SORT_NAME = 0, SORT_MTIME, SORT_KIND, SORT_SIZE, SORT_COUNT } fm_sort_t;

typedef struct {
    char     buf[FM_EDIT_MAX];
    uint32_t len, caret, anchor;
} fm_edit_t;

typedef enum {
    FOCUS_LIST = 0, FOCUS_ADDRESS, FOCUS_SEARCH, FOCUS_RENAME
} fm_focus_t;

typedef enum {
    HOT_NONE = 0,
    HOT_BACK, HOT_FORWARD, HOT_UP, HOT_REFRESH,
    HOT_CRUMB,
    HOT_ADDRESS,
    HOT_SEARCH,
    HOT_SEARCH_CLEAR,
    HOT_NAV,
    HOT_EJECT,
    HOT_CMD,
    HOT_HEADER,
    HOT_ITEM,
    HOT_LIST_BG,
    HOT_THUMB,
    HOT_TRACK,
    HOT_RENAME_BOX,
    HOT_MENU_ITEM,
    HOT_SCRIM,
    HOT_DLG_BUTTON,
    HOT_JOB_CANCEL,
    HOT_VIEW_TOGGLE,
} fm_hot_kind_t;

typedef struct {
    int32_t x, y, w, h;
    fm_hot_kind_t kind;
    int32_t a, b;
} fm_hot_t;

typedef enum {
    CMD_NONE = 0,
    CMD_OPEN, CMD_OPEN_WITH_WINE, CMD_OPEN_IN_NEW_WINDOW,
    CMD_CUT, CMD_COPY, CMD_PASTE, CMD_RENAME, CMD_DELETE,
    CMD_DELETE_FOREVER, CMD_UNDO, CMD_RESTORE, CMD_EMPTY_TRASH,
    CMD_COMPRESS, CMD_EXTRACT, CMD_OPEN_LOCATION,
    CMD_NEW_MENU, CMD_NEW_FOLDER, CMD_NEW_TEXT, CMD_NEW_VAULT, CMD_DOWNLOAD,
    CMD_SORT_MENU, CMD_SORT_NAME, CMD_SORT_MTIME, CMD_SORT_KIND, CMD_SORT_SIZE,
    CMD_SORT_ASC, CMD_SORT_DESC,
    CMD_VIEW_MENU, CMD_VIEW_DETAILS, CMD_VIEW_ICONS, CMD_TOGGLE_PREVIEW,
    CMD_TOGGLE_HIDDEN,
    CMD_SELECT_ALL, CMD_SELECT_NONE, CMD_INVERT_SELECTION, CMD_MORE_MENU,
    CMD_REFRESH, CMD_CONNECT, CMD_PROPERTIES, CMD_PROPERTIES_FOLDER,
    CMD_COUNT
} fm_cmd_t;

typedef struct {
    const char *label;
    ui_icon_t   icon;
    fm_cmd_t    cmd;
    bool        enabled;
    bool        check;
    bool        rule;
} fm_menu_item_t;

#define FM_MENU_MAX 16

typedef enum {
    DLG_NONE = 0,
    DLG_DELETE,
    DLG_EMPTY_TRASH,
    DLG_WIN32,
    DLG_PROPERTIES,
    DLG_MESSAGE,
    DLG_CONNECT,
    DLG_VAULT_CREATE,
    DLG_VAULT_OPEN,
    DLG_DISK_OPEN,
    DLG_DOWNLOAD,
} fm_dialog_t;

#define FM_DLG_LINES 12
#define FM_DLG_FIELDS 3
#define FM_DLG_FIELD_BASE 10

typedef struct {
    fm_dialog_t kind;
    char        window_title[96];
    char        title[192];
    char        key[FM_DLG_LINES][48];
    char        line[FM_DLG_LINES][256];
    uint32_t    lines;
    char        confirm[48], cancel[48];
    bool        danger;
    char        path[FM_PATH_MAX];
    ui_icon_t   icon;
    uint32_t    icon_color;

    ui_dialog_t *window;

    fm_edit_t   field[FM_DLG_FIELDS];
    const char *field_label[FM_DLG_FIELDS];
    bool        field_secret[FM_DLG_FIELDS];
    uint32_t    fields, active;

    int32_t     px, py;
    bool        pin;
    int32_t     press;
    fm_hot_t    hot[2 + FM_DLG_FIELDS];
    uint32_t    hot_count;
} fm_dialog_state_t;

typedef enum { PV_NONE = 0, PV_FOLDER, PV_TEXT, PV_IMAGE, PV_PROGRAM, PV_PLAIN, PV_MULTI } fm_preview_kind_t;

typedef struct {
    uint16_t machine;
    uint16_t subsystem;
    bool     installer;
    bool     dotnet;
    char     installer_name[32];
} fm_pe_info_t;

typedef struct {
    fm_preview_kind_t kind;
    char      path[FM_PATH_MAX];

    char     *text;
    uint32_t  text_len;
    bool      text_truncated;

    uint32_t *pixels;
    int32_t   pw, ph;
    int32_t   iw, ih;

    fm_pe_info_t pe;

    uint32_t  folder_items;
    bool      folder_more;

    uint32_t  multi_count;
    uint64_t  multi_bytes;

    file_info_t info;
    bool      info_ok;
    char      error[128];
} fm_preview_t;

typedef enum { JOB_NONE = 0, JOB_COPY, JOB_MOVE, JOB_DELETE, JOB_ZIP, JOB_UNZIP, JOB_DOWNLOAD } fm_job_op_t;

typedef struct {
    fm_job_op_t op;
    uint32_t    items_done;
    uint32_t    errors;
    uint64_t    bytes_done;
    char        current[FM_NAME_MAX];
    char        first_error[256];
    char        dest_dir[FM_PATH_MAX];
    const char *verb;
    bool        cancel;
} fm_job_status_t;

typedef struct {

    char        cwd[FM_PATH_MAX];
    char        hist[FM_HIST_MAX][FM_PATH_MAX];
    int32_t     hist_n, hist_i;
    bool        cwd_ok;
    bool        cwd_writable;

    fm_entry_t *entries;
    uint32_t    entry_count, entry_cap;
    uint32_t   *view;
    uint32_t    view_count, view_cap;
    uint64_t    listing_hash;

    fm_view_t   view_mode;
    fm_sort_t   sort;
    bool        sort_desc;
    bool        show_hidden;
    bool        search_stale;
    bool        show_preview;
    int32_t     scroll;
    int32_t     visible_rows;
    int32_t     tiles_per_row;
    int32_t     focus_index;
    int32_t     anchor_index;
    bool        ensure_visible;

    fm_focus_t  focus;
    fm_edit_t   address, search, rename;
    char        rename_from[FM_NAME_MAX];

    int32_t     px, py;
    bool        pin;
    fm_hot_t    press;
    uint64_t    last_click_ms;
    int32_t     last_click_index;
    int32_t     drag_scroll_y, drag_scroll_start;
    bool        dragging_thumb;
    struct { int32_t track_y, track_h, thumb_h, max_scroll; } scroll_geo;

    fm_hot_t    hot[FM_MAX_HOT];
    uint32_t    hot_count;

    bool        menu_open;
    int32_t     menu_x, menu_y;
    fm_menu_item_t menu[FM_MENU_MAX];
    uint32_t    menu_count;

    fm_dialog_state_t dlg;
    fm_preview_t preview;

    char        message[256];
    uint64_t    message_ms;

    bool        clip_cut;
    uint32_t    clip_count;
    bool        clip_picture;
    uint64_t    clip_checked_ms;

    uint64_t    relist_ms;

    ui_app_t   *app;
} fm_state_t;

extern fm_state_t g;

void        fm_join(const char *dir, const char *name, char *out, size_t cap);
void        fm_parent(const char *path, char *out, size_t cap);
const char *fm_basename(const char *path);
void        fm_clean_path(const char *in, char *out, size_t cap);
bool        fm_is_inside(const char *path, const char *dir);
bool        fm_path_exists(const char *path, bool *is_dir);

fm_kind_t   fm_kind_of(const char *name, bool is_dir);
const char *fm_kind_label(const fm_entry_t *e, char *buf, size_t cap);
ui_icon_t   fm_kind_icon(fm_kind_t kind);
uint32_t    fm_kind_color(fm_kind_t kind);
bool        fm_ends_with_ci(const char *text, const char *suffix);

void        fm_format_size(uint64_t bytes, char *out, size_t cap);
void        fm_format_size_exact(uint64_t bytes, char *out, size_t cap);
void        fm_format_time(int64_t sec, char *out, size_t cap);

bool        fm_load(const char *path);
bool        fm_relist(bool force);
void        fm_rebuild_view(void);
fm_entry_t *fm_view_entry(int32_t view_index);
int32_t     fm_find_view_index(const char *name);
uint32_t    fm_selected_count(uint64_t *bytes);
fm_entry_t *fm_single_selection(void);
void        fm_select_only(int32_t view_index);
void        fm_select_range(int32_t from, int32_t to, bool add);
void        fm_select_all(bool on);
void        fm_clamp_scroll(void);
int32_t     fm_rows_total(void);

void        fm_clipboard_set(bool cut);
void        fm_clipboard_refresh(bool force);
bool        fm_clipboard_has_cut(const char *path);
void        fm_paste(void);
bool        fm_delete_selection(bool forever);
void        fm_restore_selection(void);
void        fm_empty_trash(void);
void        fm_undo(void);
const char *fm_undo_label(void);
bool        fm_can_undo(void);
void        fm_remember_created(const char *path);
void        fm_compress_selection(void);
void        fm_extract(const char *archive);
bool        fm_download(const char *url);
bool        fm_job_active(void);
const fm_job_status_t *fm_job_status(void);
void        fm_job_cancel(void);
void        fm_job_tick(void);
bool        fm_unique_name(const char *dir, const char *name, bool copy_suffix,
                           char *out, size_t cap);
bool        fm_move_one(const char *src, const char *dst, bool is_dir);

const char *fm_trash_folder(void);
void        fm_trash_init(const char *home);
bool        fm_in_trash(void);
bool        fm_on_encrypted_volume(const char *path);
bool        fm_is_trashed(const char *path);
bool        fm_trash_prepare(void);
bool        fm_trash_reserve(const char *path, char *out, size_t cap);
bool        fm_trash_origin(const char *trashed, char *out, size_t cap);
void        fm_trash_forget(const char *trashed);
const char *fm_trash_records(void);
bool        fm_make_folders(const char *path);

void        fm_search_tick(void);
bool        fm_search_active(void);
bool        fm_search_limited(void);
bool        fm_contains_ci(const char *hay, const char *needle);
bool        fm_add_deep(const char *relative, const file_dirent_t *found);
void        fm_drop_deep(void);
void        fm_refresh_view(void);

void        fm_preview_update(void);
void        fm_preview_clear(void);
bool        fm_read_pe(const char *path, fm_pe_info_t *out);
const char *fm_pe_machine_label(uint16_t machine);
bool        fm_is_elf(const char *path);

uint8_t    *fm_image_decode(const uint8_t *data, uint32_t len, int *w, int *h);
void        fm_image_free(uint8_t *pixels);

void        fm_paint(ui_widget_t *w, ui_canvas_t *c);
const fm_hot_t *fm_hot_at(int32_t x, int32_t y);

void        fm_dialog_size(uint32_t *w, uint32_t *h);
void        fm_paint_dialog(ui_widget_t *w, ui_canvas_t *c);
const fm_hot_t *fm_dialog_hot_at(int32_t x, int32_t y);
void        fm_list_area(int32_t *x, int32_t *y, int32_t *w, int32_t *h);
const theme_t *fm_theme(void);

typedef struct {
    char      label[64];
    ui_icon_t icon;
    uint32_t  color;
    char      path[FM_PATH_MAX];
    bool      rule;
    bool      removable;
    bool      connected;
    bool      remote;
    bool      locked;
    bool      encrypted;
    char      vault[FM_PATH_MAX];
    uint32_t  volume;
} fm_place_t;

typedef enum {
    REMOTE_IDLE = 0,
    REMOTE_CONNECTING,
    REMOTE_CONNECTED,
    REMOTE_BUSY,
    REMOTE_BAD_ADDRESS,
    REMOTE_KEY_CHANGED,
    REMOTE_REFUSED,
    REMOTE_NOT_FOUND,
    REMOTE_NO_ANSWER,
    REMOTE_NO_FOLDER,
    REMOTE_FAILED,
    REMOTE_NOT_SHARED,
} fm_remote_result_t;

bool        fm_remote_available(void);
bool        fm_remote_is_connecting(void);
fm_remote_result_t fm_remote_connect(const char *text, const char *password);
fm_remote_result_t fm_remote_poll(char *target, size_t cap);
fm_remote_result_t fm_remote_disconnect(const char *path);
const char *fm_remote_address(void);
void        fm_remote_each(void (*found)(const char *name, const char *path, const char *vault));
bool        fm_remote_holds(const char *path);
bool        fm_vault_available(void);
bool        fm_vault_is(const char *path);
bool        fm_remote_is_vault(void);
fm_remote_result_t fm_vault_open(const char *path, const char *password, bool create);

uint32_t    fm_place_count(void);
const fm_place_t *fm_place(uint32_t i);
const char *fm_folder_display_name(const char *path);

void        fm_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void        fm_run_command(fm_cmd_t cmd);
bool        fm_command_enabled(fm_cmd_t cmd);
void        fm_open_menu(int32_t x, int32_t y, fm_cmd_t which);

void        fm_load_settings(void);
void        fm_edit_set(fm_edit_t *e, const char *text);
void        fm_edit_select_all(fm_edit_t *e);
void        fm_edit_insert(fm_edit_t *e, const char *text);
bool        fm_edit_key(fm_edit_t *e, const input_keyboard_event_t *ev);
