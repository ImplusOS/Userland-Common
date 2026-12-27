#pragma once

#include <stdbool.h>
#include <stdint.h>

typedef struct {
    int32_t pid;
} server_t;

bool server_is_running(server_t *server);
bool server_stays_up(server_t *server, uint32_t watch_ms);
void server_stop(server_t *server, uint32_t wait_ms);
bool server_open_port(uint16_t port, bool open);
