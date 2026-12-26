#pragma once

#include "Accounts.h"

void broker_server_open(void);
void broker_server_poll(const account_t *signed_in);
void broker_server_close(void);
