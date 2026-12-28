#include <stdint.h>
#include <stdbool.h>
#include <string.h>
#include <stdio.h>

#include "File.h"
#include "FileKind.h"
#include "Process.h"

#define PATH_MAX 512

static const char *FILE_MANAGER =
    "/Userland/com.ImplusOS.filemanager/com.ImplusOS.filemanager.ELF";
static const char *WINE = "/Userland/Wine/Wine.ELF";

static bool has_space(const char *s)
{
    for (; *s; ++s) if (*s == ' ' || *s == '\t') return true;
    return false;
}

static int32_t run_wine(const char *prefix, const char *path)
{
    char arg[PATH_MAX + 32];
    const char *q = has_space(path) ? "\"" : "";
    snprintf(arg, sizeof(arg), "%s%s%s%s%s", prefix ? prefix : "", prefix ? " " : "",
             q, path, q);
    return process_spawn_with_arg(WINE, arg);
}

static int hexval(char c)
{
    if (c >= '0' && c <= '9') return c - '0';
    if (c >= 'a' && c <= 'f') return c - 'a' + 10;
    if (c >= 'A' && c <= 'F') return c - 'A' + 10;
    return -1;
}

static void to_path(const char *in, char *out, uint32_t cap)
{
    const char *p = in;
    if (strncmp(p, "file://", 7) == 0) {
        p += 7;
        if (strncmp(p, "localhost/", 10) == 0) p += 9;
    }
    uint32_t o = 0;
    while (*p != '\0' && o + 1u < cap) {
        if (*p == '%' && hexval(p[1]) >= 0 && hexval(p[2]) >= 0) {
            out[o++] = (char)(hexval(p[1]) * 16 + hexval(p[2]));
            p += 3;
        } else {
            out[o++] = *p++;
        }
    }
    out[o] = '\0';
}

void _start(void);
void _start(void)
{
    char arg[PATH_MAX];
    char path[PATH_MAX];
    int32_t n = process_get_launch_argument(arg, sizeof(arg));
    if (n <= 0 || arg[0] == '\0') {
        process_exit(1);
    }

    to_path(arg, path, sizeof(path));

    file_stat_t st;
    int exists = file_stat(path, &st) >= 0 && st.exists;
    if (!exists) {
        process_exit(2);
    }

    int32_t pid;
    switch (file_kind_of(path, st.is_dir != 0u)) {
    case FILE_KIND_WIN_EXE:    pid = run_wine(NULL, path); break;
    case FILE_KIND_WIN_MSI:    pid = run_wine("msiexec.exe /i", path); break;
    case FILE_KIND_WIN_BATCH:  pid = run_wine("cmd.exe /c", path); break;
    case FILE_KIND_NATIVE_APP: pid = process_spawn(path); break;
    default:                   pid = process_spawn_with_arg(FILE_MANAGER, path); break;
    }

    process_exit(pid >= 0 ? 0 : 3);
}
