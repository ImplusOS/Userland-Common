#pragma once

#include "Broker.h"

void storage_begin(int32_t reply_fd, uint32_t uid, const char *passphrase);
void storage_poll(void);
void storage_give_volumes(uint32_t uid);
broker_result_t storage_mount(uint32_t id);
broker_result_t storage_unlock(uint32_t id);
broker_result_t storage_check(uint32_t id);
broker_result_t storage_eject(uint32_t id);
broker_result_t storage_format(uint32_t id, const char *fs_type, const char *label);
broker_result_t storage_erase_disk(uint32_t disk, const char *fs_type, const char *label);
broker_result_t storage_add_partition(uint32_t disk, uint64_t megabytes, const char *fs_type,
                                      const char *label);
broker_result_t storage_remove_partition(uint32_t id);
