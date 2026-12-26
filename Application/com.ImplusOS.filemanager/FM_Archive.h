#pragma once

#include <stdbool.h>
#include <stdint.h>

#define ARCHIVE_OPTION     "--archive "
#define ARCHIVE_TEXT_MAX   256
#define ARCHIVE_PATH_MAX   512

typedef enum { ARCHIVE_ZIP = 0, ARCHIVE_UNZIP } archive_op_t;

typedef struct {
    uint32_t items;
    uint64_t bytes;
    char     current[ARCHIVE_TEXT_MAX];
    char     error[ARCHIVE_TEXT_MAX];
    bool     finished;
} archive_progress_t;

int archive_helper(const char *request_path);
bool archive_read_progress(const char *request_path, archive_progress_t *out);
void archive_progress_path(const char *request_path, char *out, uint32_t capacity);
