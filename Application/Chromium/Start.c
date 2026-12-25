#include <stdint.h>
#include <stddef.h>

#include "File.h"
#include "Process.h"
#include "Session.h"
#include "SystemInfo.h"
#include "XSession.h"

#define CHROME_PATH "/Userland/Chromium/Resource/chrome"

#define CHROME_START_URL "http://example.com/"

#define CHROME_WINDOW_W 1024u
#define CHROME_WINDOW_H 680u

#define CHROME_BASE_ARGS \
    "--ozone-platform=x11 " \
    "--window-position=0,0 --window-size=1024,680"

#define CHROME_USER_PROFILE       ".config/chromium"
#define CHROME_SESSION_PROFILE    "/tmp/chrome-profile"

#define CHROME_LAUNCH_ARGS_FILE "/Userland/Chromium/Resource/launch.args"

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

static uint32_t cstrlen(const char *s)
{
    uint32_t n = 0;
    while (s[n] != '\0') {
        ++n;
    }
    return n;
}

static const char *build_args(const char *profile)
{
    uint32_t at = append(0, CHROME_BASE_ARGS " ", cstrlen(CHROME_BASE_ARGS " "));

    at = append(at, "--user-data-dir=", cstrlen("--user-data-dir="));
    at = append(at, profile, cstrlen(profile));
    at = append(at, " ", 1u);

    system_graphics_info_t graphics = {0};
    if (os_get_graphics_info(&graphics) >= 0 &&
        (graphics.acceleration_flags & SYSTEM_GRAPHICS_ACCEL_3D) != 0u) {
        at = append(at, "--use-angle=gles ",
                    cstrlen("--use-angle=gles "));
        at = append(at, "--ignore-gpu-blocklist ",
                    cstrlen("--ignore-gpu-blocklist "));
    }

    char extra[400];
    int64_t got = -1;
    int32_t fd = file_open(CHROME_LAUNCH_ARGS_FILE, 0);
    if (fd >= 0) {
        got = file_read(fd, extra, sizeof(extra) - 1u);
        (void)file_close(fd);
    }
    if (got > 0) {
        at = append(at, extra, (uint32_t)got);
    } else {
        at = append(at, CHROME_START_URL, cstrlen(CHROME_START_URL));
    }
    (void)at;
    return g_args;
}

void _start(void)
{
    xsession_t session;

    const char *const *env = session_profile_env();
    char profile[SESSION_PATH_MAX];
    if (env == NULL &&
        !session_user_dir(CHROME_USER_PROFILE, profile, sizeof(profile))) {
        env = session_tmp_env();
    }
    if (env != NULL) {
        uint32_t n = cstrlen(CHROME_SESSION_PROFILE);
        for (uint32_t i = 0; i <= n; ++i) profile[i] = CHROME_SESSION_PROFILE[i];
    }

    if (xsession_open(&session, "Chromium", CHROME_WINDOW_W,
                      CHROME_WINDOW_H) < 0) {
        process_exit(1);
    }

    (void)process_set_credentials(session_uid(), session_uid());

    int32_t status = xsession_run_env(&session, CHROME_PATH, build_args(profile),
                                       env);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}
