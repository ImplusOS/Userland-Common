#pragma once

#include <stdbool.h>

#include "Broker.h"

bool snapshots_restore_as(const char *argument);
broker_result_t snapshots_add(uint32_t id);
broker_result_t snapshots_remove(uint32_t id);
broker_result_t snapshots_restore(uint32_t id);
broker_result_t snapshots_format(uint32_t id, const char *label);
