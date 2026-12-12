#include <stdint.h>

#include "LinuxEnv.h"
#include "Process.h"

#define FASTFETCH_PATH "/usr/bin/fastfetch"
#define FASTFETCH_ARGS "--pipe false"

/* process_waitpid() は WNOHANG 相当で、子が動いている間は 0 を返す。
 * 一度呼んだだけでは即座に戻ってしまうので、終了するまで回す（Doom と同じ）。 */
static int32_t wait_for_exit(int32_t pid)
{
    int32_t status = 0;
    for (;;) {
        int32_t reaped = process_waitpid(pid, &status, 0);
        if (reaped == pid) {
            break;              /* exited, status valid */
        }
        if (reaped < 0) {
            break;              /* no such child */
        }
        sleep_ms(20u);
    }
    return status;
}

void _start(void)
{
    /* The signed-in user's HOME and XDG folders (none before a login). */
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
