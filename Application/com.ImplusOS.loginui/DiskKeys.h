#pragma once

#include "Broker.h"

broker_result_t disk_keys_change(uint32_t volume, const char *old_passphrase,
                                 const char *new_passphrase);
broker_result_t disk_keys_opens_itself(uint32_t volume);
broker_result_t disk_keys_open_itself(uint32_t volume, const char *passphrase, bool on);
