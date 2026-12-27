#include "RemoteLogin.h"

#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include "Accounts.h"
#include "Broker.h"
#include "File.h"
#include "Process.h"
#include "ServerTools.h"

#define SERVER_PATH      "/usr/bin/dropbear"
#define SERVER_ARGUMENTS "-F -E -R -s -w -p 22"
#define KEY_FOLDER       "/etc/dropbear"
#define SSH_PORT         22u
#define START_WATCH_MS   400u

static server_t g_server;

void remote_login_keep(void)
{
    static const char *const environment[] = {"PATH=/bin:/usr/bin", "HOME=/", NULL};
    if (server_is_running(&g_server) || access(REMOTE_LOGIN_FLAG, F_OK) != 0 ||
        access(SERVER_PATH, F_OK) != 0) {
        return;
    }
    accounts_publish();
    (void)file_mkdir(KEY_FOLDER);
    (void)file_set_owner(KEY_FOLDER, 0u, 0u, 0700u);
    g_server.pid = process_spawn_with_env(SERVER_PATH, SERVER_ARGUMENTS, environment);
}

bool remote_login_switch(bool on)
{
    if (on) {
        const int32_t fd = file_creat(REMOTE_LOGIN_FLAG);
        if (fd < 0) return false;
        (void)file_close(fd);
        remote_login_keep();
        if (!server_stays_up(&g_server, START_WATCH_MS)) {
            (void)file_unlink(REMOTE_LOGIN_FLAG);
            return false;
        }
    } else {
        if (access(REMOTE_LOGIN_FLAG, F_OK) == 0 && file_unlink(REMOTE_LOGIN_FLAG) != 0) return false;
        server_stop(&g_server, 0u);
    }
    return server_open_port(SSH_PORT, on);
}
