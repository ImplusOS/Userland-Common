#pragma once

#include "../Core/WM_State.h"

#define WM_DESKTOP_ENTRY_MAX_BYTES (16u * 1024u)

typedef struct {

    char id[64];
    char name[WM_APP_NAME_MAX];
    char comment[WM_APP_COMMENT_MAX];

    char exec[WM_APP_ARG_MAX];

    char icon[WM_APP_PATH_MAX];
    wm_app_category_t category;

    wm_app_kind_t kind;

    bool linux_backed;

    uint32_t width;
    uint32_t height;
} wm_desktop_entry_t;

uint32_t wm_desktop_entry_scan(wm_desktop_entry_t *out, uint32_t capacity);

bool wm_desktop_entry_read(const char *path, wm_desktop_entry_t *out);

bool wm_desktop_entry_resolve_icon(const char *icon, char *out, uint32_t capacity);

const char *wm_app_category_label(wm_app_category_t category);
