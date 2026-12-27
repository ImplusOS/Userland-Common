#pragma once

#include <stdbool.h>

#include "FM_Archive.h"

bool download(const char *url, const char *path, archive_progress_t *progress, void (*tell)(bool));
