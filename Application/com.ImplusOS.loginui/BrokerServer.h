#pragma once

#include <stdint.h>

void broker_server_open(void);
void broker_server_poll(uint32_t shown_uid);
void broker_server_close(void);
