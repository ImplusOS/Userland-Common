#include "DiskTable.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Deflate.h"
#include "SystemInfo.h"
#include "Volume.h"

#define ENTRY_COUNT    128u
#define ENTRY_SIZE     128u
#define TABLE_SECTORS  32u
#define HEADER_SIZE    92u
#define ALIGNMENT      2048u
#define FIRST_USABLE   34u
#define CLEARED        2048u
#define SMALLEST_DISK  (ALIGNMENT * 4u)
#define NAME_AT        56u

typedef struct {
    uint32_t disk;
    uint64_t sectors;
    uint8_t  header[VOLUME_SECTOR];
    uint8_t  entries[ENTRY_COUNT * ENTRY_SIZE];
} table_t;

static const uint8_t g_data_type[16] = {
    0xA2, 0xA0, 0xD0, 0xEB, 0xE5, 0xB9, 0x33, 0x44,
    0x87, 0xC0, 0x68, 0xB6, 0xB7, 0x26, 0x99, 0xC7,
};

static void put32(uint8_t *p, uint32_t value) { memcpy(p, &value, sizeof(value)); }
static void put64(uint8_t *p, uint64_t value) { memcpy(p, &value, sizeof(value)); }

static uint32_t get32(const uint8_t *p)
{
    uint32_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static uint64_t get64(const uint8_t *p)
{
    uint64_t value;
    memcpy(&value, p, sizeof(value));
    return value;
}

static bool make_guid(uint8_t out[16])
{
    if (getentropy(out, 16u) != 0) return false;
    out[7] = (uint8_t)((out[7] & 0x0Fu) | 0x40u);
    out[8] = (uint8_t)((out[8] & 0x3Fu) | 0x80u);
    return true;
}

static bool open_disk(uint32_t disk, table_t *t)
{
    system_disk_info_t info;
    memset(t, 0, sizeof(*t));
    if (os_get_disk_info(disk, &info) < 0 || info.sector_size != VOLUME_SECTOR) return false;
    t->disk = disk;
    t->sectors = info.total_bytes / VOLUME_SECTOR;
    return t->sectors >= SMALLEST_DISK;
}

static uint32_t header_crc(const uint8_t *header)
{
    uint8_t copy[HEADER_SIZE];
    memcpy(copy, header, sizeof(copy));
    put32(copy + 16, 0u);
    return crc32_update(0u, copy, sizeof(copy));
}

static bool read_table(uint32_t disk, table_t *t)
{
    return open_disk(disk, t) && os_raw_block_read(disk, 1u, t->header, 1u) >= 0 &&
           memcmp(t->header, "EFI PART", 8u) == 0 && get32(t->header + 12) == HEADER_SIZE &&
           get32(t->header + 16) == header_crc(t->header) &&
           get64(t->header + 72) == 2u && get32(t->header + 80) == ENTRY_COUNT &&
           get32(t->header + 84) == ENTRY_SIZE &&
           os_raw_block_read(disk, 2u, t->entries, TABLE_SECTORS) >= 0 &&
           get32(t->header + 88) == crc32_update(0u, t->entries, sizeof(t->entries));
}

static bool write_header(table_t *t, uint64_t at, uint64_t other, uint64_t entries_at)
{
    put64(t->header + 24, at);
    put64(t->header + 32, other);
    put64(t->header + 72, entries_at);
    put32(t->header + 16, header_crc(t->header));
    return os_raw_block_write(t->disk, at, t->header, 1u) >= 0;
}

static bool write_table(table_t *t)
{
    const uint64_t last = t->sectors - 1u;
    put64(t->header + 48, last - TABLE_SECTORS - 1u);
    put32(t->header + 88, crc32_update(0u, t->entries, sizeof(t->entries)));
    return os_raw_block_write(t->disk, last - TABLE_SECTORS, t->entries, TABLE_SECTORS) >= 0 &&
           write_header(t, last, 1u, last - TABLE_SECTORS) &&
           os_raw_block_write(t->disk, 2u, t->entries, TABLE_SECTORS) >= 0 &&
           write_header(t, 1u, last, 2u);
}

static bool clear_start(const table_t *t)
{
    static const uint8_t zero[64u * VOLUME_SECTOR];
    for (uint64_t at = 0u; at < CLEARED; at += 64u) {
        if (os_raw_block_write(t->disk, at, zero, 64u) < 0) return false;
    }
    uint8_t protective[VOLUME_SECTOR] = {0};
    const uint64_t covered = t->sectors - 1u;
    uint8_t *entry = protective + 446;
    entry[2] = 2u;
    entry[4] = 0xEEu;
    memset(entry + 5, 0xFF, 3u);
    put32(entry + 8, 1u);
    put32(entry + 12, covered > UINT32_MAX ? UINT32_MAX : (uint32_t)covered);
    protective[510] = 0x55u;
    protective[511] = 0xAAu;
    return os_raw_block_write(t->disk, 0u, protective, 1u) >= 0;
}

bool disk_table_erase(uint32_t disk)
{
    table_t *t = malloc(sizeof(*t));
    bool done = false;
    if (t != NULL && open_disk(disk, t) && make_guid(t->header + 56)) {
        memcpy(t->header, "EFI PART", 8u);
        put32(t->header + 8, 0x00010000u);
        put32(t->header + 12, HEADER_SIZE);
        put64(t->header + 40, FIRST_USABLE);
        put32(t->header + 80, ENTRY_COUNT);
        put32(t->header + 84, ENTRY_SIZE);
        done = clear_start(t) && write_table(t);
    }
    free(t);
    return done;
}

static bool is_used(const uint8_t *entry)
{
    static const uint8_t none[16];
    return memcmp(entry, none, sizeof(none)) != 0;
}

static uint64_t align_up(uint64_t sector)
{
    return (sector + ALIGNMENT - 1u) / ALIGNMENT * ALIGNMENT;
}

static uint64_t gap_after(const table_t *t, uint64_t start)
{
    uint64_t end = t->sectors - TABLE_SECTORS - 1u;
    for (uint32_t i = 0u; i < ENTRY_COUNT; ++i) {
        const uint8_t *entry = t->entries + i * ENTRY_SIZE;
        if (!is_used(entry)) continue;
        const uint64_t first = get64(entry + 32);
        const uint64_t last = get64(entry + 40);
        if (first <= start && start <= last) return 0u;
        if (first > start && first < end) end = first;
    }
    return end > start ? (end - start) / ALIGNMENT * ALIGNMENT : 0u;
}

static uint64_t largest_gap(const table_t *t, uint64_t *start_out)
{
    uint64_t start = align_up(get64(t->header + 40));
    uint64_t best = gap_after(t, start);
    *start_out = start;
    for (uint32_t i = 0u; i < ENTRY_COUNT; ++i) {
        const uint8_t *entry = t->entries + i * ENTRY_SIZE;
        if (!is_used(entry)) continue;
        start = align_up(get64(entry + 40) + 1u);
        const uint64_t gap = gap_after(t, start);
        if (gap > best) {
            best = gap;
            *start_out = start;
        }
    }
    return best;
}

bool disk_table_add(uint32_t disk, uint64_t sectors, uint64_t *first_out)
{
    table_t *t = malloc(sizeof(*t));
    bool done = false;
    if (t != NULL && read_table(disk, t)) {
        uint64_t start;
        const uint64_t gap = largest_gap(t, &start);
        const uint64_t size = sectors == DISK_TABLE_ALL_FREE ? gap : align_up(sectors);
        uint8_t *entry = t->entries;
        const uint8_t *end = t->entries + sizeof(t->entries);
        while (entry < end && is_used(entry)) entry += ENTRY_SIZE;
        if (entry < end && size != 0u && size <= gap && make_guid(entry + 16)) {
            memcpy(entry, g_data_type, sizeof(g_data_type));
            put64(entry + 32, start);
            put64(entry + 40, start + size - 1u);
            put64(entry + 48, 0u);
            memset(entry + NAME_AT, 0, ENTRY_SIZE - NAME_AT);
            *first_out = start;
            done = write_table(t);
        }
    }
    free(t);
    return done;
}

static uint8_t *entry_at(table_t *t, uint64_t first_sector)
{
    for (uint32_t i = 0u; i < ENTRY_COUNT; ++i) {
        uint8_t *entry = t->entries + i * ENTRY_SIZE;
        if (is_used(entry) && get64(entry + 32) == first_sector) return entry;
    }
    return NULL;
}

bool disk_table_mark_data(uint32_t disk, uint64_t first_sector)
{
    table_t *t = malloc(sizeof(*t));
    uint8_t *entry = t != NULL && read_table(disk, t) ? entry_at(t, first_sector) : NULL;
    bool done = entry != NULL;
    if (done && memcmp(entry, g_data_type, sizeof(g_data_type)) != 0) {
        memcpy(entry, g_data_type, sizeof(g_data_type));
        done = write_table(t);
    }
    free(t);
    return done;
}

bool disk_table_remove(uint32_t disk, uint64_t first_sector)
{
    table_t *t = malloc(sizeof(*t));
    uint8_t *entry = t != NULL && read_table(disk, t) ? entry_at(t, first_sector) : NULL;
    bool done = false;
    if (entry != NULL) {
        memset(entry, 0, ENTRY_SIZE);
        done = write_table(t);
    }
    free(t);
    return done;
}
