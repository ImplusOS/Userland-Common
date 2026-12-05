#pragma once

/*
 * com.ImplusOS.filemanager -- shared state and the interfaces between its
 * parts (see Main.c for what the program is and how it is put together):
 *
 *   FM_Model.c    the folder on screen: listing, file kinds, sorting,
 *                 search filter, selection, formatting
 *   FM_Jobs.c     copy / move / delete run a little per frame, and the
 *                 clipboard shared by every file manager window
 *   FM_Preview.c  the preview pane's content and what a Windows program is
 *   FM_Paint.c    everything drawn, and the clickable regions it records
 *   Main.c        input, commands, launching, the entry point
 */

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

#include "UI.h"
#include "File.h"

#define FM_PATH_MAX    512
#define FM_NAME_MAX    256
#define FM_HIST_MAX    64
#define FM_MAX_HOT     700
#define FM_EDIT_MAX    FM_PATH_MAX

/* Geometry, in pixels. */
#define FM_TOP_H       52      /* navigation buttons, address, search   */
#define FM_CMD_H       48      /* the command bar                       */
#define FM_STATUS_H    30
#define FM_NAV_W       212
#define FM_PREVIEW_W   300
#define FM_ROW_H       30
#define FM_HEAD_H      34
#define FM_TILE_W      112
#define FM_TILE_H      112
#define FM_SCROLLBAR_W 10

/* Where Wine is and where Linux programs get their window from. */
#define FM_WINE_LAUNCHER  "/Userland/Wine/Wine.ELF"
#define FM_LINUX_HOST     "/Userland/com.ImplusOS.linuxapp/com.ImplusOS.linuxapp.ELF"
#define FM_SELF           "/Userland/com.ImplusOS.filemanager/com.ImplusOS.filemanager.ELF"

typedef enum {
    KIND_FOLDER = 0,
    KIND_FILE,          /* nothing more is known                       */
    KIND_TEXT,          /* worth showing in the preview as text        */
    KIND_IMAGE,         /* decodable for the preview                   */
    KIND_WIN_EXE,       /* a Windows program: run through Wine         */
    KIND_WIN_MSI,       /* Windows Installer package: wine msiexec /i  */
    KIND_WIN_BATCH,     /* .bat / .cmd: wine cmd /c                    */
    KIND_NATIVE_APP,    /* an ImplusOS program (*.ELF)                 */
    KIND_ARCHIVE,
    KIND_AUDIO,
    KIND_VIDEO,
    KIND_DESKTOP,       /* freedesktop.org desktop entry               */
    KIND_DOCUMENT,      /* pdf, office documents                       */
    KIND_COUNT
} fm_kind_t;

typedef struct {
    char     name[FM_NAME_MAX];
    uint32_t size;
    int64_t  mtime;         /* seconds since 1970 UTC; 0 = unknown     */
    uint8_t  is_dir;
    uint8_t  is_link;
    uint8_t  kind;          /* fm_kind_t                               */
    uint8_t  selected;
    uint8_t  hidden;        /* dot file                                */
    uint8_t  info_ok;       /* mtime / is_link came from the kernel    */
    uint8_t  shown;         /* in the view (passes the filter)         */
} fm_entry_t;

typedef enum { VIEW_DETAILS = 0, VIEW_ICONS } fm_view_t;
typedef enum { SORT_NAME = 0, SORT_MTIME, SORT_KIND, SORT_SIZE, SORT_COUNT } fm_sort_t;

/* One line of editable text: the address bar, the search box and the name
 * being typed in a rename. The selection is [min(anchor, caret),
 * max(anchor, caret)); UTF-8 aware for the caret moves and deletes. */
typedef struct {
    char     buf[FM_EDIT_MAX];
    uint32_t len, caret, anchor;
} fm_edit_t;

typedef enum {
    FOCUS_LIST = 0, FOCUS_ADDRESS, FOCUS_SEARCH, FOCUS_RENAME
} fm_focus_t;

/* Clickable things a paint drew; looked up by the pointer handler. */
typedef enum {
    HOT_NONE = 0,
    HOT_BACK, HOT_FORWARD, HOT_UP, HOT_REFRESH,
    HOT_CRUMB,          /* a = segment index                            */
    HOT_ADDRESS,        /* the address bar outside the crumbs           */
    HOT_SEARCH,
    HOT_SEARCH_CLEAR,
    HOT_NAV,            /* a = place index                              */
    HOT_CMD,            /* a = fm_cmd_t                                 */
    HOT_HEADER,         /* a = fm_sort_t                                */
    HOT_ITEM,           /* a = view index                               */
    HOT_LIST_BG,        /* the list's empty area                        */
    HOT_THUMB,
    HOT_TRACK,          /* b = +1 / -1                                  */
    HOT_RENAME_BOX,
    HOT_MENU_ITEM,      /* a = fm_cmd_t                                 */
    HOT_SCRIM,
    HOT_DLG_BUTTON,     /* a = 0 confirm, 1 cancel                      */
    HOT_JOB_CANCEL,
    HOT_VIEW_TOGGLE,    /* a = fm_view_t (status bar)                   */
} fm_hot_kind_t;

typedef struct {
    int32_t x, y, w, h;
    fm_hot_kind_t kind;
    int32_t a, b;
} fm_hot_t;

/* Every command, whether it came from the command bar, a menu or a key. */
typedef enum {
    CMD_NONE = 0,
    CMD_OPEN, CMD_OPEN_WITH_WINE, CMD_OPEN_IN_NEW_WINDOW,
    CMD_CUT, CMD_COPY, CMD_PASTE, CMD_RENAME, CMD_DELETE,
    CMD_NEW_MENU, CMD_NEW_FOLDER, CMD_NEW_TEXT,
    CMD_SORT_MENU, CMD_SORT_NAME, CMD_SORT_MTIME, CMD_SORT_KIND, CMD_SORT_SIZE,
    CMD_SORT_ASC, CMD_SORT_DESC,
    CMD_VIEW_MENU, CMD_VIEW_DETAILS, CMD_VIEW_ICONS, CMD_TOGGLE_PREVIEW,
    CMD_TOGGLE_HIDDEN,
    CMD_SELECT_ALL, CMD_SELECT_NONE, CMD_INVERT_SELECTION, CMD_MORE_MENU,
    CMD_REFRESH, CMD_PROPERTIES, CMD_PROPERTIES_FOLDER,
    CMD_COUNT
} fm_cmd_t;

typedef struct {
    const char *label;
    ui_icon_t   icon;
    fm_cmd_t    cmd;
    bool        enabled;
    bool        check;          /* draw a check mark                    */
    bool        rule;           /* a divider above this item            */
} fm_menu_item_t;

#define FM_MENU_MAX 16

typedef enum {
    DLG_NONE = 0,
    DLG_DELETE,         /* confirm deleting the selection               */
    DLG_WIN32,          /* a 32-bit Windows program: run it anyway?     */
    DLG_PROPERTIES,
    DLG_MESSAGE,        /* an error or notice with one button           */
} fm_dialog_t;

#define FM_DLG_LINES 12

/* The open dialog. It is a window of its own (ui_dialog_open), modal to the
 * file manager's: `window` while it is on screen. */
typedef struct {
    fm_dialog_t kind;
    char        window_title[96];           /* its title bar; "" = ファイル */
    char        title[192];
    char        key[FM_DLG_LINES][48];      /* left column (properties)  */
    char        line[FM_DLG_LINES][256];
    uint32_t    lines;
    char        confirm[48], cancel[48];
    bool        danger;
    char        path[FM_PATH_MAX];          /* what the dialog is about  */
    ui_icon_t   icon;
    uint32_t    icon_color;

    ui_dialog_t *window;
    /* the pointer over it, and its buttons as last painted */
    int32_t     px, py;
    bool        pin;
    int32_t     press;                      /* button down on, -1 none   */
    fm_hot_t    hot[2];
    uint32_t    hot_count;
} fm_dialog_state_t;

/* The preview pane's content for one path. */
typedef enum { PV_NONE = 0, PV_FOLDER, PV_TEXT, PV_IMAGE, PV_PROGRAM, PV_PLAIN, PV_MULTI } fm_preview_kind_t;

typedef struct {
    uint16_t machine;           /* IMAGE_FILE_MACHINE_*; 0 = not a PE   */
    uint16_t subsystem;         /* 2 GUI, 3 console                     */
    bool     installer;         /* NSIS / Inno Setup self-extractor     */
    bool     dotnet;
    char     installer_name[32];
} fm_pe_info_t;

typedef struct {
    fm_preview_kind_t kind;
    char      path[FM_PATH_MAX];
    /* PV_TEXT */
    char     *text;
    uint32_t  text_len;
    bool      text_truncated;
    /* PV_IMAGE: scaled to fit the pane */
    uint32_t *pixels;
    int32_t   pw, ph;           /* scaled size                          */
    int32_t   iw, ih;           /* the image's own size                 */
    /* PV_PROGRAM */
    fm_pe_info_t pe;
    /* PV_FOLDER */
    uint32_t  folder_items;
    bool      folder_more;
    /* PV_MULTI */
    uint32_t  multi_count;
    uint64_t  multi_bytes;
    /* shared */
    file_info_t info;
    bool      info_ok;
    char      error[128];
} fm_preview_t;

/* A copy, move or delete in progress (FM_Jobs.c). */
typedef enum { JOB_NONE = 0, JOB_COPY, JOB_MOVE, JOB_DELETE } fm_job_op_t;

typedef struct {
    fm_job_op_t op;
    uint32_t    items_done;
    uint32_t    errors;
    uint64_t    bytes_done;
    char        current[FM_NAME_MAX];
    char        first_error[256];
    char        dest_dir[FM_PATH_MAX];
    char        select_after[FM_NAME_MAX]; /* top-level name to select  */
    bool        cancel;
    bool        rename;         /* a folder rename run as a move  */
} fm_job_status_t;

typedef struct {
    /* where we are */
    char        cwd[FM_PATH_MAX];
    char        hist[FM_HIST_MAX][FM_PATH_MAX];
    int32_t     hist_n, hist_i;
    bool        cwd_ok;             /* the last listing worked          */
    bool        cwd_writable;

    /* the folder's contents, and the filtered + sorted view of them */
    fm_entry_t *entries;
    uint32_t    entry_count, entry_cap;
    uint32_t   *view;
    uint32_t    view_count, view_cap;
    uint64_t    listing_hash;       /* names + sizes, for auto-refresh  */

    /* presentation */
    fm_view_t   view_mode;
    fm_sort_t   sort;
    bool        sort_desc;
    bool        show_hidden;
    bool        show_preview;
    int32_t     scroll;             /* first visible row (details) or tile row */
    int32_t     visible_rows;
    int32_t     tiles_per_row;
    int32_t     focus_index;        /* view index with the focus ring   */
    int32_t     anchor_index;       /* for shift-click ranges           */
    bool        ensure_visible;

    /* text input */
    fm_focus_t  focus;
    fm_edit_t   address, search, rename;
    char        rename_from[FM_NAME_MAX];

    /* pointer */
    int32_t     px, py;
    bool        pin;
    fm_hot_t    press;
    uint64_t    last_click_ms;
    int32_t     last_click_index;
    int32_t     drag_scroll_y, drag_scroll_start;
    bool        dragging_thumb;
    struct { int32_t track_y, track_h, thumb_h, max_scroll; } scroll_geo;

    /* hot regions of the last paint */
    fm_hot_t    hot[FM_MAX_HOT];
    uint32_t    hot_count;

    /* menu */
    bool        menu_open;
    int32_t     menu_x, menu_y;
    fm_menu_item_t menu[FM_MENU_MAX];
    uint32_t    menu_count;

    fm_dialog_state_t dlg;
    fm_preview_t preview;

    /* status line: transient messages override the item count */
    char        message[256];
    uint64_t    message_ms;

    /* clipboard as last read (FM_Jobs.c) */
    bool        clip_cut;
    uint32_t    clip_count;
    uint64_t    clip_checked_ms;

    /* periodic re-listing of a writable folder */
    uint64_t    relist_ms;

    ui_app_t   *app;
} fm_state_t;

extern fm_state_t g;

/* ---- FM_Model.c ---------------------------------------------------- */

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

bool        fm_load(const char *path);          /* list cwd = path */
bool        fm_relist(bool force);              /* reload if changed */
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

/* ---- FM_Jobs.c ----------------------------------------------------- */

void        fm_clipboard_set(bool cut);
void        fm_clipboard_refresh(bool force);
bool        fm_clipboard_has_cut(const char *path);
void        fm_paste(void);
void        fm_delete_selection(void);
bool        fm_job_active(void);
const fm_job_status_t *fm_job_status(void);
void        fm_job_cancel(void);
void        fm_job_tick(void);
bool        fm_unique_name(const char *dir, const char *name, bool copy_suffix,
                           char *out, size_t cap);
bool        fm_move_one(const char *src, const char *dst, bool is_dir);

/* ---- FM_Preview.c -------------------------------------------------- */

void        fm_preview_update(void);
void        fm_preview_clear(void);
bool        fm_read_pe(const char *path, fm_pe_info_t *out);
const char *fm_pe_machine_label(uint16_t machine);
bool        fm_is_elf(const char *path);

/* ---- FM_Image.c ---------------------------------------------------- */

/* RGBA, 8 bits per channel; NULL for anything it cannot decode. */
uint8_t    *fm_image_decode(const uint8_t *data, uint32_t len, int *w, int *h);
void        fm_image_free(uint8_t *pixels);

/* ---- FM_Paint.c ---------------------------------------------------- */

void        fm_paint(ui_widget_t *w, ui_canvas_t *c);
const fm_hot_t *fm_hot_at(int32_t x, int32_t y);
/* The dialog window (g.dlg): the content size it needs, its painter, and
 * its buttons as last painted (HOT_DLG_BUTTON, a = 0 confirm, 1 cancel). */
void        fm_dialog_size(uint32_t *w, uint32_t *h);
void        fm_paint_dialog(ui_widget_t *w, ui_canvas_t *c);
const fm_hot_t *fm_dialog_hot_at(int32_t x, int32_t y);
void        fm_list_area(int32_t *x, int32_t *y, int32_t *w, int32_t *h);
const theme_t *fm_theme(void);

/* ---- Main.c -------------------------------------------------------- */

/* The navigation pane's destinations (resolved once at start). */
typedef struct {
    char      label[64];
    ui_icon_t icon;
    uint32_t  color;
    char      path[FM_PATH_MAX];
    bool      rule;             /* a divider above this one             */
} fm_place_t;

uint32_t    fm_place_count(void);
const fm_place_t *fm_place(uint32_t i);
const char *fm_folder_display_name(const char *path);

void        fm_status(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
void        fm_run_command(fm_cmd_t cmd);
bool        fm_command_enabled(fm_cmd_t cmd);
void        fm_open_menu(int32_t x, int32_t y, fm_cmd_t which);

/* ---- FM_Edit.c ----------------------------------------------------- */

void        fm_edit_set(fm_edit_t *e, const char *text);
void        fm_edit_select_all(fm_edit_t *e);
bool        fm_edit_key(fm_edit_t *e, const input_keyboard_event_t *ev);
