#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "Nfs.h"

bool serve_prepare(nfs_t *nfs, uint32_t local_uid, uint32_t local_gid);
void serve(int device);
