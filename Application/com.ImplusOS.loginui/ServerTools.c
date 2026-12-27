#include "ServerTools.h"

#include "Firewall.h"
#include "Process.h"

#define WAIT_NO_HANG     1
#define SIGNAL_TERMINATE 15
#define LOOK_AGAIN_MS    20u

bool server_is_running(server_t *server)
{
    int32_t status = 0;
    if (server->pid > 0 && process_waitpid(server->pid, &status, WAIT_NO_HANG) != 0) {
        server->pid = 0;
    }
    return server->pid > 0;
}

bool server_stays_up(server_t *server, uint32_t watch_ms)
{
    const uint64_t until = get_uptime_ms() + watch_ms;
    while (server_is_running(server)) {
        if (get_uptime_ms() >= until) return true;
        sleep_ms(LOOK_AGAIN_MS);
    }
    return false;
}

void server_stop(server_t *server, uint32_t wait_ms)
{
    if (!server_is_running(server)) return;
    (void)process_send_signal(server->pid, SIGNAL_TERMINATE);
    if (wait_ms != 0u && server_stays_up(server, wait_ms)) {
        (void)process_kill(server->pid);
        (void)server_stays_up(server, wait_ms);
    }
}

bool server_open_port(uint16_t port, bool open)
{
    firewall_state_t state;
    if (!firewall_load(&state)) return false;
    const bool changed = open ? firewall_allow_port(&state, FIREWALL_TCP, port)
                              : firewall_forget_port(&state, FIREWALL_TCP, port);
    if (open && !changed) return false;
    return firewall_save(&state) && firewall_set(&state) >= 0;
}
