#include "Desks.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "BrokerServer.h"
#include "Process.h"
#include "FileShare.h"
#include "RemoteLogin.h"
#include "Window.h"

#define WM_PATH          "/Userland/com.ImplusOS.windowmanager/com.ImplusOS.windowmanager.elf"
#define NOTIFIER_PATH    "/Userland/com.ImplusOS.sysnotif/com.ImplusOS.sysnotif.elf"
#define OWN_PATH         "/Userland/com.ImplusOS.loginui/com.ImplusOS.loginui.elf"
#define CLEAN_ARGUMENT   "clean "
#define DESKS_MAX        8u
#define PID_LIMIT        1024
#define PROCESS_NAME_MAX 64u
#define STATE_UNUSED     0u
#define STATE_TERMINATED 3u
#define STATE_ZOMBIE     5u
#define SIGNAL_TERMINATE 15
#define WAIT_NO_HANG     1
#define POLITE_END_MS    3000u
#define FORCED_END_MS    3000u
#define SWITCH_TRIES     100u
#define WM_PRIORITY      3
#define ROOT_UID         0u
#define NO_PROCESS       (-1)

typedef char process_names_t[PID_LIMIT][PROCESS_NAME_MAX];

typedef struct {
    bool             used;
    bool             ready;
    bool             wants_to_leave;
    account_t        account;
    int32_t          wm;
    int32_t          notifier;
    desk_tries_t     tries;
    process_names_t *before;
} desk_t;

static desk_t          g_desks[DESKS_MAX];
static process_names_t g_before_all;
static desk_t         *g_shown;

static desk_t *desk_of(uint32_t uid)
{
    for (uint32_t i = 0u; i < DESKS_MAX; ++i) {
        if (g_desks[i].used && g_desks[i].account.uid == uid) return &g_desks[i];
    }
    return NULL;
}

uint32_t desks_count(void)
{
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < DESKS_MAX; ++i) count += g_desks[i].used ? 1u : 0u;
    return count;
}

bool desks_any_shown(void)
{
    return g_shown != NULL;
}

const account_t *desks_find(uint32_t uid)
{
    const desk_t *desk = desk_of(uid);
    return desk != NULL ? &desk->account : NULL;
}

desk_tries_t *desks_tries(uint32_t uid)
{
    desk_t *desk = desk_of(uid);
    return desk != NULL ? &desk->tries : NULL;
}

bool desks_ask_leave(uint32_t uid)
{
    desk_t *desk = desk_of(uid);
    if (desk == NULL || desk != g_shown) return false;
    desk->wants_to_leave = true;
    return true;
}

static bool running_process(int32_t pid, char name[PROCESS_NAME_MAX])
{
    process_perf_info_t info;
    memset(&info, 0, sizeof(info));
    if (get_process_perf_info(pid, &info) < 0 || info.is_thread ||
        info.state == STATE_UNUSED || info.state == STATE_TERMINATED ||
        info.state == STATE_ZOMBIE) return false;
    memcpy(name, info.name, PROCESS_NAME_MAX);
    name[PROCESS_NAME_MAX - 1u] = '\0';
    return true;
}

static void remember_running(process_names_t names)
{
    for (int32_t pid = 0; pid < PID_LIMIT; ++pid) {
        if (!running_process(pid, names[pid])) names[pid][0] = '\0';
    }
}

static bool ran_before(process_names_t names, int32_t pid, const char *name)
{
    return names[pid][0] != '\0' && strcmp(names[pid], name) == 0;
}

static bool belongs_to(const desk_t *desk, int32_t pid, const char *name)
{
    const uint32_t uid = process_get_uid(pid);
    if (uid == desk->account.uid) return !ran_before(*desk->before, pid, name);
    return uid == ROOT_UID && desks_count() == 1u && !ran_before(g_before_all, pid, name);
}

static uint32_t each_of_desk(const desk_t *desk, bool force, bool act)
{
    uint32_t count = 0u;
    char name[PROCESS_NAME_MAX];
    const int32_t self = process_get_current_pid();
    for (int32_t pid = 1; pid < PID_LIMIT; ++pid) {
        if (pid == self || !running_process(pid, name) || !belongs_to(desk, pid, name)) continue;
        ++count;
        if (act) (void)(force ? process_kill(pid) : process_send_signal(pid, SIGNAL_TERMINATE));
    }
    return count;
}

static void reap(desk_t *desk)
{
    int32_t status = 0;
    if (desk->notifier > 0 && process_waitpid(desk->notifier, &status, WAIT_NO_HANG) != 0) {
        desk->notifier = NO_PROCESS;
    }
    if (desks_count() == 1u) {
        while (process_waitpid(-1, &status, WAIT_NO_HANG) > 0) { }
    }
}

static void end_programs(desk_t *desk)
{
    (void)each_of_desk(desk, false, true);
    const uint64_t polite = get_uptime_ms() + POLITE_END_MS;
    while (get_uptime_ms() < polite) {
        reap(desk);
        if (each_of_desk(desk, false, false) == 0u) break;
        sleep_ms(50);
    }
    const uint64_t forced = get_uptime_ms() + FORCED_END_MS;
    while (each_of_desk(desk, true, true) != 0u && get_uptime_ms() < forced) {
        sleep_ms(50);
        reap(desk);
    }
    reap(desk);
}

int desks_clean_as(const char *argument)
{
    if (strncmp(argument, CLEAN_ARGUMENT, sizeof(CLEAN_ARGUMENT) - 1u) != 0) return 0;
    const uint32_t uid = (uint32_t)strtoul(argument + sizeof(CLEAN_ARGUMENT) - 1u, NULL, 10);
    if (uid >= ACCOUNT_UID_FIRST && process_set_credentials(uid, uid) == 0) {
        accounts_clean_shared_folders();
    }
    return 1;
}

static void clean_shared_folders(uint32_t uid)
{
    char argument[32];
    int32_t status = 0;
    snprintf(argument, sizeof(argument), CLEAN_ARGUMENT "%u", (unsigned)uid);
    const int32_t pid = process_spawn_with_arg(OWN_PATH, argument);
    if (pid > 0) (void)process_waitpid(pid, &status, 0);
}

static bool switch_to(int32_t pid)
{
    for (uint32_t i = 0u; i < SWITCH_TRIES; ++i) {
        const int32_t in_the_way = desktop_show(pid);
        if (in_the_way <= 0) return in_the_way == 0;
        (void)process_kill(in_the_way);
        sleep_ms(10);
    }
    return false;
}

void desks_take_screen(void)
{
    (void)switch_to(DESKTOP_NONE);
    g_shown = NULL;
}

bool desks_resume(uint32_t uid)
{
    desk_t *desk = desk_of(uid);
    if (desk == NULL || !switch_to(desk->wm)) return false;
    accounts_choose_session(uid);
    desk->wants_to_leave = false;
    g_shown = desk;
    return true;
}

bool desks_start(const account_t *account, const account_t *list, uint32_t count)
{
    desk_t *desk = NULL;
    for (uint32_t i = 0u; i < DESKS_MAX && desk == NULL; ++i) {
        if (!g_desks[i].used) desk = &g_desks[i];
    }
    process_names_t *before = desk != NULL ? malloc(sizeof(*before)) : NULL;
    if (before == NULL) return false;
    remember_running(*before);
    if (desks_count() == 0u) {
        memcpy(g_before_all, *before, sizeof(g_before_all));
        broker_server_open();
    }
    *desk = (desk_t){.used = true, .account = *account, .wm = NO_PROCESS,
                     .notifier = NO_PROCESS, .before = before};
    accounts_begin_session(account, list, count);
    desk->wm = process_spawn(WM_PATH);
    if (desk->wm > 0) (void)process_set_priority(desk->wm, WM_PRIORITY);
    if (desk->wm > 0 && desks_resume(account->uid)) return true;
    if (desk->wm > 0) (void)process_kill(desk->wm);
    desks_finish(account->uid);
    return false;
}

void desks_finish(uint32_t uid)
{
    desk_t *desk = desk_of(uid);
    if (desk == NULL) return;
    if (g_shown == desk) desks_take_screen();
    end_programs(desk);
    clean_shared_folders(uid);
    accounts_end_session(&desk->account);
    free(desk->before);
    desk->before = NULL;
    desk->used = false;
    if (desks_count() == 0u) broker_server_close();
    remote_login_keep();
    file_share_keep();
}

static bool has_ended(const desk_t *desk)
{
    int32_t status = 0;
    return process_waitpid(desk->wm, &status, WAIT_NO_HANG) == desk->wm;
}

desks_event_t desks_poll(account_t *who)
{
    if (desks_count() == 0u) return DESKS_NOTHING;
    broker_server_poll(g_shown != NULL ? g_shown->account.uid : ROOT_UID);
    for (uint32_t i = 0u; i < DESKS_MAX; ++i) {
        desk_t *desk = &g_desks[i];
        if (!desk->used || !has_ended(desk)) continue;
        *who = desk->account;
        if (desk == g_shown) return DESKS_ENDED;
        desks_finish(desk->account.uid);
    }
    if (g_shown == NULL) return DESKS_NOTHING;
    if (g_shown->wants_to_leave) {
        g_shown->wants_to_leave = false;
        *who = g_shown->account;
        return DESKS_LEFT;
    }
    if (!g_shown->ready) {
        if (window_get_wm_pid() != g_shown->wm) return DESKS_STARTING;
        g_shown->ready = true;
        g_shown->notifier = process_spawn(NOTIFIER_PATH);
    }
    return DESKS_NOTHING;
}
