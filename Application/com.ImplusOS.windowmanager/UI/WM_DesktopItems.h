#pragma once

#include "../Core/WM_State.h"
#include "../../../API/Source/FileKind.h"

#define WM_DESKTOP_ITEMS_MAX 200u
#define WM_DESKTOP_NAME_MAX  256u
#define WM_DESKTOP_PATH_MAX  512u
#define WM_DESKTOP_NO_CELL   (-1)

typedef enum {
    WM_DESKTOP_APP = 0,
    WM_DESKTOP_TRASH,
    WM_DESKTOP_FOLDER,
    WM_DESKTOP_FILE,
} wm_desktop_kind_t;

typedef struct {
    wm_desktop_kind_t  kind;
    file_kind_t        file_kind;
    char               name[WM_DESKTOP_NAME_MAX];
    char               path[WM_DESKTOP_PATH_MAX];
    char               argument[WM_APP_ARG_MAX];
    wm_launcher_app_t *entry;
    int32_t            column, row;
    bool               selected;
    uint64_t           appeared_ms;
} wm_desktop_item_t;

void wm_desktop_items_load(const wm_state_t *state);
bool wm_desktop_items_changed(void);
uint32_t wm_desktop_items_count(void);
wm_desktop_item_t *wm_desktop_items_at(uint32_t index);
int32_t wm_desktop_items_find(const char *path);

bool wm_desktop_items_fit(uint32_t columns, uint32_t rows);
int32_t wm_desktop_items_in_cell(int32_t column, int32_t row);
void wm_desktop_items_move_selected(int32_t columns, int32_t rows);
void wm_desktop_items_arrange(void);

const wm_launcher_app_t *wm_desktop_item_app(const wm_state_t *state,
                                             const wm_desktop_item_t *item);
const char *wm_desktop_item_label(const wm_state_t *state, const wm_desktop_item_t *item);
bool wm_desktop_item_is_file(const wm_desktop_item_t *item);

const char *wm_desktop_folder(void);
const char *wm_desktop_trash_folder(void);

bool wm_desktop_has_app(const wm_launcher_app_t *app);
void wm_desktop_add_app(const wm_state_t *state, const wm_launcher_app_t *app);
void wm_desktop_remove_app(const wm_state_t *state, const char *path, const char *argument);
bool wm_desktop_any_hidden(void);
void wm_desktop_show_hidden(const wm_state_t *state);
