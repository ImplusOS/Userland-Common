#include <stdint.h>
#include <string.h>

#include "LinuxEnv.h"
#include "Process.h"
#include "Session.h"
#include "Socket.h"
#include "Window.h"

#define COMPOSITOR_PATH "/Userland/com.ImplusOS.waylandcompositor/com.ImplusOS.waylandcompositor.ELF"
#define GTK3_DEMO_PATH  "/usr/bin/gtk3-demo"
#define WL_SOCKET_NAME  "wayland-0"

#define COMPOSITOR_READY_TIMEOUT_MS 10000u
#define COMPOSITOR_POLL_MS            25u

static int32_t wait_for_exit(int32_t pid)
{
    int32_t status = 0;
    for (;;) {
        int32_t reaped = process_waitpid(pid, &status, 0);
        if (reaped == pid) break;
        if (reaped < 0) break;
        sleep_ms(100);
    }
    return status;
}

void _start(void)
{
    char arg[128];
    memset(arg, 0, sizeof(arg));
    (void)process_get_launch_argument(arg, (uint32_t)sizeof(arg));

    const char *client = GTK3_DEMO_PATH;
    const char *slash = strchr(arg, '/');
    if (slash != NULL) client = slash;

    const char *compositor_arg = (strstr(arg, "panel") != NULL) ? "panel" : "";

    int32_t compositor = -1;
    char socket_path[SESSION_PATH_MAX];
    if (!session_runtime_path(WL_SOCKET_NAME, socket_path, sizeof(socket_path))) process_exit(1);
    if (unix_socket_is_listening(socket_path) <= 0) {
        compositor = process_spawn_with_arg(COMPOSITOR_PATH, compositor_arg);
        if (compositor < 0) {
            process_exit(1);
        }

        uint32_t waited = 0u;
        while (waited < COMPOSITOR_READY_TIMEOUT_MS) {
            if (unix_socket_is_listening(socket_path) > 0) break;
            sleep_ms(COMPOSITOR_POLL_MS);
            waited += COMPOSITOR_POLL_MS;
        }
        if (waited >= COMPOSITOR_READY_TIMEOUT_MS) {
            (void)process_kill(compositor);
            process_exit(1);
        }
    }

    linux_env_t env;
    linux_env_init(&env);
    (void)linux_env_add_session(&env);
    (void)linux_env_load_for_program(&env, client);
    (void)linux_env_load_profile(&env, "x11-client");

    int32_t pid = process_spawn_with_env(client, "",
                                         linux_env_entries(&env));
    if (pid < 0) {
        if (compositor > 0) (void)process_kill(compositor);
        process_exit(1);
    }

    int32_t status = wait_for_exit(pid);

    if (compositor > 0) (void)process_kill(compositor);
    process_exit(status);
}
