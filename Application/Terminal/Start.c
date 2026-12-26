#include <stdint.h>
#include <stddef.h>

#include "Process.h"
#include "XSession.h"

#define XTERM_PATH "/usr/bin/xterm"

#define XTERM_ARGS "-fa LiberationMono -fd NotoSansMonoCJKJP -fs 10 " \
                   "-bg black -fg white +sb -ut " \
                   "-geometry 80x24 -e /bin/sh /bin/imsession"

#define XTERM_RESOURCES "/Userland/Terminal/Resource/XTerm.ad"

#define TERMINAL_WINDOW_W 800u
#define TERMINAL_WINDOW_H 480u

void _start(void)
{
    xsession_t session;

    if (xsession_open(&session, "Terminal", TERMINAL_WINDOW_W,
                      TERMINAL_WINDOW_H) < 0) {
        process_exit(1);
    }

    static const char *const environment[] = {
        "XENVIRONMENT=" XTERM_RESOURCES, NULL,
    };
    int32_t status = xsession_run_env(&session, XTERM_PATH, XTERM_ARGS, environment);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}
