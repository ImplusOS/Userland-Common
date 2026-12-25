#include <stdint.h>
#include <stddef.h>

#include "File.h"
#include "Graphics.h"
#include "Process.h"
#include "Session.h"
#include "XSession.h"

#define DISCORD_PATH "/Userland/Discord/Resource/discord"

#define DISCORD_WINDOW_W 1280u
#define DISCORD_WINDOW_H 760u

#define SCREEN_MARGIN_W 40u
#define SCREEN_MARGIN_H 120u

#define DISCORD_LAUNCH_ARGS_FILE "/Userland/Discord/Resource/launch.args"

static char g_args[512];

static uint32_t append(uint32_t at, const char *text, uint32_t len)
{
    for (uint32_t i = 0; i < len && at + 1u < sizeof(g_args); ++i) {
        char c = text[i];
        if (c == '\n' || c == '\r' || c == '\t') {
            c = ' ';
        }
        g_args[at++] = c;
    }
    g_args[at] = '\0';
    return at;
}

static const char *build_args(void)
{
    char extra[400];
    int64_t got = -1;
    int32_t fd = file_open(DISCORD_LAUNCH_ARGS_FILE, 0);
    if (fd >= 0) {
        got = file_read(fd, extra, sizeof(extra) - 1u);
        (void)file_close(fd);
    }
    if (got <= 0) {
        return NULL;
    }
    (void)append(0, extra, (uint32_t)got);
    return g_args;
}

static uint32_t clamp(uint32_t value, uint32_t limit)
{
    return value > limit ? limit : value;
}

void _start(void)
{

    const char *const *env = session_profile_env();

    uint32_t width = DISCORD_WINDOW_W;
    uint32_t height = DISCORD_WINDOW_H;
    uint32_t screen_w = get_display_width();
    uint32_t screen_h = get_display_height();
    if (screen_w > SCREEN_MARGIN_W) width = clamp(width, screen_w - SCREEN_MARGIN_W);
    if (screen_h > SCREEN_MARGIN_H) height = clamp(height, screen_h - SCREEN_MARGIN_H);

    xsession_t session;
    if (xsession_open(&session, "Discord", width, height) < 0) {
        process_exit(1);
    }

    (void)process_set_credentials(session_uid(), session_uid());

    int32_t status = xsession_run_env(&session, DISCORD_PATH, build_args(), env);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}
