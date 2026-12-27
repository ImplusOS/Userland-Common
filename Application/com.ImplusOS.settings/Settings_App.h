#pragma once

#include "UI.h"
#include "Settings.h"

#include <stdbool.h>
#include <stdint.h>

#define PAGE_MARGIN  24
#define ROW_HEIGHT   48
#define FIELD_MAX    128u
#define MESSAGE_MAX  160u

typedef enum {
    PAGE_DISPLAY = 0,
    PAGE_LOOK,
    PAGE_SOUND,
    PAGE_INPUT,
    PAGE_TIME,
    PAGE_ACCESS,
    PAGE_ACCOUNTS,
    PAGE_NETWORK,
    PAGE_STORAGE,
    PAGE_POWER,
    PAGE_ABOUT,
    PAGE_COUNT
} page_id_t;

typedef void (*hot_action_t)(int32_t index);

#define ROW_ACTIONS_MAX 4u

typedef struct {
    const char  *button;
    hot_action_t action;
} row_action_t;

typedef struct {
    char     text[FIELD_MAX];
    uint32_t length;
    bool     secret;
} text_field_t;

extern desktop_settings_t g_settings;

const theme_t *theme_now(void);
void settings_changed(void);
void select_page_top(void);

void row_heading(const char *text);
void row_note(const char *text, bool error);
void row_text(const char *label, const char *value);
void row_switch(const char *label, const char *detail, bool on, hot_action_t action);
void row_choice(const char *label, const char *detail, bool chosen,
                hot_action_t action, int32_t index);
void row_button(const char *label, const char *button, hot_action_t action, int32_t index);
void row_actions(const char *label, const char *detail, const row_action_t *actions,
                 uint32_t count, int32_t index);
void row_slider(const char *label, uint32_t value, hot_action_t action);
void row_field(const char *label, text_field_t *field);

void clear_field(text_field_t *field);
void focus_field(text_field_t *field);

const char *page_title(page_id_t page);
void page_draw(page_id_t page);
void page_opened(page_id_t page);
void pages_tick(void);
