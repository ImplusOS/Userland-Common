#include <stdint.h>
#include <stddef.h>

#include "File.h"
#include "Process.h"
#include "Session.h"
#include "XSession.h"

#define FIREFOX_PATH "/Userland/FireFox/Resource/firefox-bin"

#define FIREFOX_START_URL "https://www.google.com/"

#define FIREFOX_WINDOW_W 1280u
#define FIREFOX_WINDOW_H  720u

#define FIREFOX_BASE_ARGS ""
#define FIREFOX_LAUNCH_ARGS_FILE "/Userland/FireFox/Resource/launch.args"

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

static const char *build_args(void)
{

    uint32_t at = 0u;
    if (FIREFOX_BASE_ARGS[0] != '\0') {
        at = append(0, FIREFOX_BASE_ARGS, cstrlen(FIREFOX_BASE_ARGS));
        at = append(at, " ", 1u);
    }

    char extra[400];
    int64_t got = -1;
    int32_t fd = file_open(FIREFOX_LAUNCH_ARGS_FILE, 0);
    if (fd >= 0) {
        got = file_read(fd, extra, sizeof(extra) - 1u);
        (void)file_close(fd);
    }
    if (got > 0) {
        (void)append(at, extra, (uint32_t)got);
    } else {
        (void)append(at, FIREFOX_START_URL, cstrlen(FIREFOX_START_URL));
    }
    return g_args;
}

void _start(void)
{
    xsession_t session;

    const char *const *env = session_profile_env();

    if (xsession_open(&session,
                      "FireFox",
                      FIREFOX_WINDOW_W,
                      FIREFOX_WINDOW_H) < 0) {
        process_exit(1);
    }

    (void)process_set_credentials(session_uid(), session_uid());

    int32_t status = xsession_run_env(&session,
                                      FIREFOX_PATH,
                                      build_args(),
                                      env);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}
