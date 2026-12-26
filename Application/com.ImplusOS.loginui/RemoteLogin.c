#include "RemoteLogin.h"

#include <stdint.h>
#include <stdlib.h>
#include <unistd.h>

#include "Accounts.h"
#include "Broker.h"
#include "File.h"
#include "Firewall.h"
#include "Process.h"

#define SERVER_PATH      "/usr/bin/dropbear"
#define SERVER_ARGUMENTS "-F -E -R -s -w -p 22"
#define KEY_FOLDER       "/etc/dropbear"
#define SSH_PORT         22u
#define WAIT_NO_HANG     1
#define SIGNAL_TERMINATE 15
#define START_WATCH_MS   400u

static int32_t g_server = -1;

static bool is_running(void)
{
    int32_t status = 0;
    if (g_server >= 0 && process_waitpid(g_server, &status, WAIT_NO_HANG) != 0) g_server = -1;
    return g_server >= 0;
}

void remote_login_keep(void)
{
    static const char *const environment[] = {"PATH=/bin:/usr/bin", "HOME=/", NULL};
    if (is_running() || access(REMOTE_LOGIN_FLAG, F_OK) != 0 || access(SERVER_PATH, F_OK) != 0) {
        return;
    }
    accounts_publish();
    (void)file_mkdir(KEY_FOLDER);
    (void)file_set_owner(KEY_FOLDER, 0u, 0u, 0700u);
    g_server = process_spawn_with_env(SERVER_PATH, SERVER_ARGUMENTS, environment);
}

static bool stays_up(void)
{
    const uint64_t until = get_uptime_ms() + START_WATCH_MS;
    while (is_running()) {
        if (get_uptime_ms() >= until) return true;
        sleep_ms(20);
    }
    return false;
}

bool remote_login_switch(bool on)
{
    firewall_state_t state;
    if (on) {
        const int32_t fd = file_creat(REMOTE_LOGIN_FLAG);
        if (fd < 0) return false;
        (void)file_close(fd);
        remote_login_keep();
        if (!stays_up()) {
            (void)file_unlink(REMOTE_LOGIN_FLAG);
            return false;
        }
    } else {
        if (access(REMOTE_LOGIN_FLAG, F_OK) == 0 && file_unlink(REMOTE_LOGIN_FLAG) != 0) return false;
        if (is_running()) (void)process_send_signal(g_server, SIGNAL_TERMINATE);
    }
    if (!firewall_load(&state)) return false;
    const bool changed = on ? firewall_allow_port(&state, FIREWALL_TCP, SSH_PORT)
                            : firewall_forget_port(&state, FIREWALL_TCP, SSH_PORT);
    if (on && !changed) return false;
    return firewall_save(&state) && firewall_set(&state) >= 0;
}
