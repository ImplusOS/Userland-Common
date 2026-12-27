#pragma once

#include <stdbool.h>
#include <stddef.h>

#include "../API/Source/Keymap.h"

typedef struct {
    void (*ask)(char *out, size_t capacity, const char *status, keymap_layout_t *layout);
    void (*tell)(const char *text);
} disk_unlock_screen_t;

bool disk_unlock_is_needed(void);
void disk_unlock_run(const disk_unlock_screen_t *screen);
