#include <stdint.h>
#include <stddef.h>

#include "Graphics.h"
#include "Process.h"
#include "XSession.h"

#define DEFAULT_WINDOW_W 1024u
#define DEFAULT_WINDOW_H 680u

#define SCREEN_MARGIN_W 40u
#define SCREEN_MARGIN_H 120u

static uint32_t parse_u32(const char *text, const char **end)
{
    uint32_t value = 0u;
    while (*text >= '0' && *text <= '9') {
        value = value * 10u + (uint32_t)(*text - '0');
        if (value > 100000u) value = 100000u;
        ++text;
    }
    if (end) *end = text;
    return value;
}

static int parse_geometry(const char *field, uint32_t *width, uint32_t *height)
{
    const char *cursor = NULL;
    uint32_t w = parse_u32(field, &cursor);
    if (w == 0u || cursor == field || *cursor != 'x') return 0;
    const char *after = NULL;
    uint32_t h = parse_u32(cursor + 1, &after);
    if (h == 0u || *after != '\0') return 0;
    *width = w;
    *height = h;
    return 1;
}

static const char *basename_of(const char *path)
{
    const char *last = path;
    for (const char *p = path; *p; ++p) {
        if (*p == '/') last = p + 1;
    }
    return last;
}

static uint32_t clamp(uint32_t value, uint32_t limit)
{
    return value > limit ? limit : value;
}

void _start(void)
{
    static char argument[512];
    if (process_get_launch_argument(argument, (uint32_t)sizeof(argument)) < 0 ||
        argument[0] == '\0') {
        process_exit(1);
    }

    char *title = NULL;
    uint32_t width = DEFAULT_WINDOW_W;
    uint32_t height = DEFAULT_WINDOW_H;
    char *command = argument;
    for (int field = 0; field < 2; ++field) {
        char *separator = NULL;
        for (char *p = command; *p; ++p) {
            if (*p == '|') { separator = p; break; }
        }
        if (separator == NULL) break;
        *separator = '\0';
        if (!parse_geometry(command, &width, &height)) {
            if (title == NULL) title = command;
            else break;
        }
        command = separator + 1;
    }
    if (command[0] != '/') {
        process_exit(1);
    }

    char *arguments = NULL;
    for (char *p = command; *p; ++p) {
        if (*p == ' ') { *p = '\0'; arguments = p + 1; break; }
    }
    if (title == NULL || title[0] == '\0') title = (char *)basename_of(command);

    uint32_t screen_w = get_display_width();
    uint32_t screen_h = get_display_height();
    if (screen_w > SCREEN_MARGIN_W) width = clamp(width, screen_w - SCREEN_MARGIN_W);
    if (screen_h > SCREEN_MARGIN_H) height = clamp(height, screen_h - SCREEN_MARGIN_H);

    xsession_t session;
    if (xsession_open(&session, title, width, height) < 0) {
        process_exit(1);
    }

    int32_t status = xsession_run(&session, command,
                                  (arguments && arguments[0]) ? arguments : NULL);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}
