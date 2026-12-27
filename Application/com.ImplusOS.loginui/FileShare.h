#pragma once

#include <stdbool.h>

bool file_share_switch(const char *user, const char *password);
void file_share_forget(const char *user);
void file_share_keep(void);
