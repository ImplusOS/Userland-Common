#pragma once

#include <stdbool.h>
#include <stdint.h>

#define DISK_TABLE_ALL_FREE 0u

bool disk_table_erase(uint32_t disk);
bool disk_table_add(uint32_t disk, uint64_t sectors, uint64_t *first_out);
bool disk_table_mark_data(uint32_t disk, uint64_t first_sector);
bool disk_table_remove(uint32_t disk, uint64_t first_sector);
