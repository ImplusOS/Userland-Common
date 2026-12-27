#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "Accounts.h"

typedef enum {
    DESKS_NOTHING,
    DESKS_STARTING,
    DESKS_LEFT,
    DESKS_ENDED,
} desks_event_t;

typedef struct {
    uint32_t failures;
    uint64_t wait_until_ms;
} desk_tries_t;

int desks_clean_as(const char *argument);

bool desks_start(const account_t *account, const account_t *list, uint32_t count);
bool desks_resume(uint32_t uid);

uint32_t desks_count(void);
bool desks_any_shown(void);
const account_t *desks_find(uint32_t uid);
desk_tries_t *desks_tries(uint32_t uid);

bool desks_ask_leave(uint32_t uid);

desks_event_t desks_poll(account_t *who);
void desks_take_screen(void);
void desks_finish(uint32_t uid);
