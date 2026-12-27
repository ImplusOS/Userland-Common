#pragma once

#include "Broker.h"

broker_result_t disk_keys_change(uint32_t volume, const char *old_passphrase,
                                 const char *new_passphrase);
