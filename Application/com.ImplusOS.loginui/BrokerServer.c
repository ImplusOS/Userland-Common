#include "BrokerServer.h"

#include <stdbool.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "Broker.h"
#include "Desks.h"
#include "DiskKeys.h"
#include "FileShare.h"
#include "Firewall.h"
#include "Network.h"
#include "Process.h"
#include "RemoteLogin.h"
#include "Settings.h"
#include "Snapshots.h"
#include "StorageServer.h"
#include "../../API/Source/Socket.h"

#define LISTEN_BACKLOG     8
#define REQUEST_TIME_MS    500u
#define FREE_TRIES         3u
#define WAIT_POWER_MAX     6u
#define NOTHING_YET        (-11)

static int32_t g_listener = -1;

void broker_server_open(void)
{
    g_listener = unix_socket_open();
    if (g_listener < 0) return;
    if (unix_socket_bind(g_listener, BROKER_SOCKET) < 0 ||
        unix_socket_listen(g_listener, LISTEN_BACKLOG) < 0) {
        broker_server_close();
    }
}

void broker_server_close(void)
{
    if (g_listener >= 0) (void)unix_socket_close(g_listener);
    g_listener = -1;
}

static bool receive(int32_t fd, broker_request_t *request)
{
    uint8_t *p = (uint8_t *)request;
    uint32_t left = sizeof(*request);
    const uint64_t deadline = get_uptime_ms() + REQUEST_TIME_MS;
    while (left != 0u) {
        const int32_t n = unix_socket_recv(fd, p, left);
        if (n == NOTHING_YET && get_uptime_ms() < deadline) {
            sleep_ms(1);
            continue;
        }
        if (n <= 0) return false;
        p += n;
        left -= (uint32_t)n;
    }
    request->name[sizeof(request->name) - 1u] = '\0';
    request->own_password[sizeof(request->own_password) - 1u] = '\0';
    request->new_password[sizeof(request->new_password) - 1u] = '\0';
    request->text[sizeof(request->text) - 1u] = '\0';
    request->fs_type[sizeof(request->fs_type) - 1u] = '\0';
    request->label[sizeof(request->label) - 1u] = '\0';
    return request->magic == BROKER_MAGIC;
}

static broker_result_t check_password(const account_t *signed_in, const char *password)
{
    desk_tries_t *tries = desks_tries(signed_in->uid);
    if (tries == NULL) return BROKER_FAILED;
    if (get_uptime_ms() < tries->wait_until_ms) return BROKER_TRY_LATER;
    if (accounts_verify(signed_in->name, password)) {
        tries->failures = 0u;
        return BROKER_DONE;
    }
    ++tries->failures;
    if (tries->failures > FREE_TRIES) {
        const uint32_t power = tries->failures - FREE_TRIES;
        tries->wait_until_ms = get_uptime_ms() +
                               (1000ull << (power < WAIT_POWER_MAX ? power : WAIT_POWER_MAX));
    }
    return BROKER_WRONG_PASSWORD;
}

static broker_result_t add_account(const broker_request_t *request)
{
    account_t list[ACCOUNTS_MAX];
    const uint32_t count = accounts_load(list, ACCOUNTS_MAX);
    if (request->new_password[0] == '\0' ||
        accounts_check_name(request->name, list, count) != NULL ||
        !accounts_create(request->name, request->new_password)) return BROKER_FAILED;
    accounts_publish();
    return BROKER_DONE;
}

static broker_result_t remove_account(const char *name, bool with_files)
{
    account_t list[ACCOUNTS_MAX];
    const uint32_t count = accounts_load(list, ACCOUNTS_MAX);
    bool known = false;
    for (uint32_t i = 0u; i < count; ++i) {
        if (strcmp(list[i].name, name) != 0) continue;
        if (desks_find(list[i].uid) != NULL) return BROKER_BUSY;
        known = true;
    }
    if (!known || !accounts_remove(name)) {
        return BROKER_FAILED;
    }
    file_share_forget(name);
    const bool cleaned = !with_files || accounts_remove_files(name);
    accounts_publish();
    return cleaned ? BROKER_DONE : BROKER_FILES_LEFT;
}

static broker_result_t set_clock(const char *text)
{
    const struct timespec now = {.tv_sec = (time_t)strtoll(text, NULL, 10), .tv_nsec = 0};
    return now.tv_sec > 0 && clock_settime(CLOCK_REALTIME, &now) == 0 ? BROKER_DONE : BROKER_FAILED;
}

static broker_result_t change_storage(const account_t *signed_in, const broker_request_t *request)
{
    const broker_result_t allowed = check_password(signed_in, request->own_password);
    if (allowed != BROKER_DONE) return allowed;
    switch (request->operation) {
    case BROKER_VOLUME_FORMAT:
        return storage_format(request->target, request->fs_type, request->label);
    case BROKER_DISK_ERASE:
        return storage_erase_disk(request->target, request->fs_type, request->label);
    case BROKER_PARTITION_ADD:
        return storage_add_partition(request->target, request->megabytes, request->fs_type,
                                     request->label);
    case BROKER_SNAPSHOT_REMOVE:
        return snapshots_remove(request->target);
    case BROKER_SNAPSHOT_RESTORE:
        return snapshots_restore(request->target);
    default:
        return storage_remove_partition(request->target);
    }
}

static broker_result_t change_firewall(const account_t *signed_in,
                                       const broker_request_t *request)
{
    const broker_result_t allowed = check_password(signed_in, request->own_password);
    if (allowed != BROKER_DONE) return allowed;
    const uint8_t protocol = (uint8_t)(request->target >> 16);
    const uint16_t port = (uint16_t)request->target;
    firewall_state_t state;
    bool good = firewall_load(&state);
    if (request->operation == BROKER_FIREWALL_SWITCH) {
        state.enabled = request->target;
    } else if (request->operation == BROKER_NETWORK_SHARE) {
        net_link_info_t link;
        memset(state.shared, 0, sizeof(state.shared));
        if (request->target != 0u) {
            good = good && net_get_link(0u, &link) >= 0 && link.name[0] != '\0';
            if (good) snprintf(state.shared, sizeof(state.shared), "%s", link.name);
        }
    } else if (request->operation == BROKER_FIREWALL_ALLOW) {
        good = good && firewall_allow_port(&state, protocol, port);
    } else {
        good = good && firewall_forget_port(&state, protocol, port);
    }
    return good && firewall_save(&state) && firewall_set(&state) >= 0 ? BROKER_DONE
                                                                     : BROKER_FAILED;
}

static broker_result_t carry_out(const account_t *signed_in, broker_request_t *request)
{
    broker_result_t allowed;
    switch (request->operation) {
    case BROKER_VERIFY:
        return check_password(signed_in, request->own_password);
    case BROKER_SET_PASSWORD:
        allowed = check_password(signed_in, request->own_password);
        if (allowed != BROKER_DONE) return allowed;
        return accounts_set_password(signed_in->name, request->new_password) ? BROKER_DONE
                                                                             : BROKER_FAILED;
    case BROKER_ADD_ACCOUNT:
        return add_account(request);
    case BROKER_REMOVE_ACCOUNT:
    case BROKER_REMOVE_ACCOUNT_AND_FILES:
        allowed = check_password(signed_in, request->own_password);
        if (allowed != BROKER_DONE) return allowed;
        return remove_account(request->name,
                              request->operation == BROKER_REMOVE_ACCOUNT_AND_FILES);
    case BROKER_REMOTE_LOGIN:
        allowed = check_password(signed_in, request->own_password);
        if (allowed != BROKER_DONE) return allowed;
        return remote_login_switch(request->target != 0u) ? BROKER_DONE : BROKER_FAILED;
    case BROKER_FILE_SHARE:
        allowed = check_password(signed_in, request->own_password);
        if (allowed != BROKER_DONE) return allowed;
        return file_share_switch(signed_in->name, request->new_password) ? BROKER_DONE
                                                                         : BROKER_FAILED;
    case BROKER_SWITCH_USER:
        return desks_ask_leave(signed_in->uid) ? BROKER_DONE : BROKER_FAILED;
    case BROKER_SAVE_MACHINE:
        return settings_store_machine_text(request->text) ? BROKER_DONE : BROKER_FAILED;
    case BROKER_SET_CLOCK:
        return set_clock(request->text);
    case BROKER_VOLUME_MOUNT:
        return storage_mount(request->target);
    case BROKER_VOLUME_UNLOCK:
        return storage_unlock(request->target);
    case BROKER_VOLUME_CHANGE_KEY:
        return disk_keys_change(request->target, request->text, request->new_password);
    case BROKER_VOLUME_AUTO_STATE:
        return disk_keys_opens_itself(request->target);
    case BROKER_VOLUME_AUTO_ON:
    case BROKER_VOLUME_AUTO_OFF:
        return disk_keys_open_itself(request->target, request->new_password,
                                     request->operation == BROKER_VOLUME_AUTO_ON);
    case BROKER_VOLUME_CHECK:
        return storage_check(request->target);
    case BROKER_SNAPSHOT_ADD:
        return snapshots_add(request->target);
    case BROKER_VOLUME_EJECT:
        return storage_eject(request->target);
    case BROKER_VOLUME_FORMAT:
    case BROKER_DISK_ERASE:
    case BROKER_PARTITION_ADD:
    case BROKER_PARTITION_REMOVE:
    case BROKER_SNAPSHOT_REMOVE:
    case BROKER_SNAPSHOT_RESTORE:
        return change_storage(signed_in, request);
    case BROKER_FIREWALL_SWITCH:
    case BROKER_FIREWALL_ALLOW:
    case BROKER_FIREWALL_FORGET:
    case BROKER_NETWORK_SHARE:
        return change_firewall(signed_in, request);
    default:
        return BROKER_FAILED;
    }
}

void broker_server_poll(uint32_t shown_uid)
{
    if (g_listener < 0) return;
    int32_t fd;
    while ((fd = unix_socket_accept(g_listener)) >= 0) {
        broker_request_t request;
        memset(&request, 0, sizeof(request));
        const int64_t peer = unix_socket_peer_uid(fd);
        const account_t *signed_in = peer > 0 ? desks_find((uint32_t)peer) : NULL;
        if (signed_in != NULL && receive(fd, &request)) {
            storage_begin(fd, signed_in->uid, request.new_password);
            const uint32_t answer = carry_out(signed_in, &request);
            if (answer == BROKER_WORKING) {
                memset(&request, 0, sizeof(request));
                continue;
            }
            (void)unix_socket_send(fd, &answer, sizeof(answer));
        }
        memset(&request, 0, sizeof(request));
        (void)unix_socket_close(fd);
    }
    storage_poll();
    if (shown_uid != 0u) storage_give_volumes(shown_uid);
}
