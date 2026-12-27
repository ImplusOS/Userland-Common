#include "FileShare.h"

#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "Accounts.h"
#include "Broker.h"
#include "File.h"
#include "Process.h"
#include "ServerTools.h"

#define PRIVATE_FOLDER   FILE_SHARE_FOLDER "/private"
#define CONFIG_PATH      PRIVATE_FOLDER "/smb.conf"
#define SERVER_PATH      "/usr/bin/smbd"
#define SERVER_ARGUMENTS "-F --no-process-group -s " CONFIG_PATH
#define TOOL_PATH        "/usr/bin/smbpasswd"
#define LOG_FOLDER       "/var/log/samba"
#define SMB_PORT         445u
#define START_WATCH_MS   1500u
#define STOP_WAIT_MS     3000u
#define TOOL_WAIT_MS     30000u
#define WAIT_NO_HANG     1

static const char g_config[] =
    "[global]\n"
    "server role = standalone server\n"
    "server string = ImplusOS\n"
    "security = user\n"
    "map to guest = never\n"
    "restrict anonymous = 2\n"
    "passdb backend = tdbsam:" PRIVATE_FOLDER "/users.tdb\n"
    "private dir = " PRIVATE_FOLDER "\n"
    "state directory = " PRIVATE_FOLDER "\n"
    "cache directory = /run/samba\n"
    "lock directory = /run/samba\n"
    "pid directory = /run/samba\n"
    "ncalrpc dir = /run/samba/rpc\n"
    "smb ports = 445\n"
    "disable netbios = yes\n"
    "server min protocol = SMB3\n"
    "server signing = mandatory\n"
    "server smb encrypt = desired\n"
    "max smbd processes = 64\n"
    "load printers = no\n"
    "printing = bsd\n"
    "printcap name = /dev/null\n"
    "disable spoolss = yes\n"
    "store dos attributes = no\n"
    "map archive = no\n"
    "ea support = no\n"
    "log file = " LOG_FOLDER "/log.%m\n"
    "max log size = 100\n"
    "log level = 0\n"
    "[homes]\n"
    "comment = %U\n"
    "browseable = no\n"
    "read only = no\n"
    "valid users = %S\n"
    "create mask = 0644\n"
    "directory mask = 0755\n";

static server_t g_server;

static bool marker_of(const char *user, char *out, size_t size)
{
    const int length = snprintf(out, size, FILE_SHARE_USERS "/%s", user);
    return length > 0 && (size_t)length < size;
}

static uint32_t count_users(void)
{
    const int32_t dir = file_opendir(FILE_SHARE_USERS);
    file_dirent_t entry;
    uint32_t count = 0u;
    while (dir >= 0 && file_readdir(dir, &entry) > 0) {
        if (entry.name[0] != '.') ++count;
    }
    if (dir >= 0) (void)file_closedir(dir);
    return count;
}

static bool write_config(void)
{
    const uint32_t length = (uint32_t)strlen(g_config);
    (void)file_unlink(CONFIG_PATH);
    const int32_t fd = file_creat(CONFIG_PATH);
    if (fd < 0) return false;
    const bool written = file_write(fd, g_config, length) == (int64_t)length;
    return file_close(fd) == 0 && written;
}

static bool prepare(void)
{
    static const char *const folders[] = {
        FILE_SHARE_FOLDER, FILE_SHARE_USERS, PRIVATE_FOLDER, "/run/samba", "/var/log", LOG_FOLDER,
    };
    for (uint32_t i = 0u; i < sizeof(folders) / sizeof(folders[0]); ++i) {
        (void)file_mkdir(folders[i]);
    }
    if (file_set_owner(PRIVATE_FOLDER, 0u, 0u, 0700u) != 0) return false;
    accounts_publish();
    return write_config();
}

void file_share_keep(void)
{
    static const char *const environment[] = {"PATH=/bin:/usr/bin", "HOME=/", NULL};
    if (server_is_running(&g_server) || access(SERVER_PATH, F_OK) != 0 || count_users() == 0u ||
        !prepare()) {
        return;
    }
    g_server.pid = process_spawn_with_env(SERVER_PATH, SERVER_ARGUMENTS, environment);
}

static bool run_tool(const char *task, const char *user, const char *password)
{
    static const char *const environment[] = {"PATH=/bin:/usr/bin", "HOME=/", NULL};
    char arguments[256];
    int32_t input[2];
    snprintf(arguments, sizeof(arguments), "-L -c " CONFIG_PATH " %s %s", task, user);
    if (file_pipe(input) != 0) return false;
    for (uint32_t i = 0u; i < 2u && password != NULL; ++i) {
        (void)file_write(input[1], password, strlen(password));
        (void)file_write(input[1], "\n", 1u);
    }
    const int32_t stdio[3] = {input[0], -1, -1};
    const int32_t pid = process_spawn_with_stdio(TOOL_PATH, arguments, environment, stdio);
    (void)file_close(input[0]);
    (void)file_close(input[1]);
    const uint64_t deadline = get_uptime_ms() + TOOL_WAIT_MS;
    int32_t status = 1;
    if (pid <= 0) return false;
    while (process_waitpid(pid, &status, WAIT_NO_HANG) != pid) {
        if (get_uptime_ms() > deadline) {
            (void)process_kill(pid);
            return false;
        }
        sleep_ms(10);
    }
    return status == 0;
}

static bool restart(void)
{
    server_stop(&g_server, STOP_WAIT_MS);
    if (count_users() == 0u) return server_open_port(SMB_PORT, false);
    file_share_keep();
    return server_stays_up(&g_server, START_WATCH_MS) && server_open_port(SMB_PORT, true);
}

static bool switch_on(const char *user, const char *password, const char *marker)
{
    if (strchr(password, '\n') != NULL || !prepare() || !run_tool("-a -s", user, password)) {
        return false;
    }
    const int32_t fd = file_creat(marker);
    if (fd < 0) return false;
    (void)file_close(fd);
    if (restart()) return true;
    (void)file_unlink(marker);
    (void)run_tool("-x", user, NULL);
    (void)restart();
    return false;
}

bool file_share_switch(const char *user, const char *password)
{
    char marker[128];
    if (!marker_of(user, marker, sizeof(marker))) return false;
    if (password[0] != '\0') return switch_on(user, password, marker);
    if (access(marker, F_OK) != 0) return true;
    if (file_unlink(marker) != 0) return false;
    const bool removed = prepare() && run_tool("-x", user, NULL);
    return restart() && removed;
}

void file_share_forget(const char *user)
{
    (void)file_share_switch(user, "");
}
