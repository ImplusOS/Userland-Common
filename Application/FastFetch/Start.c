#include <stdint.h>

#include "LinuxEnv.h"
#include "Process.h"

#define FASTFETCH_PATH "/usr/bin/fastfetch"
#define FASTFETCH_ARGS "--pipe false"

static int32_t wait_for_exit(int32_t pid)
{
    int32_t status = 0;
    for (;;) {
        int32_t reaped = process_waitpid(pid, &status, 0);
        if (reaped == pid) {
            break;
        }
        if (reaped < 0) {
            break;
        }
        sleep_ms(20u);
    }
    return status;
}

void _start(void)
{

    static linux_env_t env;
    linux_env_init(&env);
    (void)linux_env_add_session(&env);
    (void)linux_env_load_for_program(&env, FASTFETCH_PATH);
    int32_t pid = process_spawn_with_env(FASTFETCH_PATH, FASTFETCH_ARGS,
                                         linux_env_entries(&env));
    if (pid < 0) {
        process_exit(1);
    }

    int32_t status = wait_for_exit(pid);
    process_exit(status);
}
