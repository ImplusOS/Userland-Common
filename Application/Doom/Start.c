#include <stdint.h>
#include <stddef.h>

#include "Process.h"
#include "XSession.h"

#define DOOM_PATH "/Userland/Doom/Resource/linuxxdoom-x86_64"

#define DOOM_WINDOW_W 1024u
#define DOOM_WINDOW_H 640u

void _start(void)
{
    xsession_t session;

    if (xsession_open(&session, "Doom (X11)", DOOM_WINDOW_W,
                      DOOM_WINDOW_H) < 0) {
        process_exit(1);
    }

    int32_t status = xsession_run(&session, DOOM_PATH, NULL);

    xsession_close(&session);
    process_exit(status < 0 ? 1 : status);
}
