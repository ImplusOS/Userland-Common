#include "StorageServer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "DiskTable.h"
#include "Process.h"
#include "Volume.h"
#include "../../API/Source/Socket.h"

#define SECTORS_PER_MB  2048u
#define ERROR_BUSY      (-16)
#define LEAVE_UNMOUNTED 0u
#define MOUNT_FOUND     1u
#define TOOL_SHELL      "/bin/busybox"
#define TOOL_SCRIPT     "sh /usr/bin/volume-tool "
#define TOOL_WAIT_MS    30000u
#define TOOL_REPAIRED   3
#define TOOL_BUSY       4
#define WAIT_NO_HANG    1
#define JOBS_MAX        4u

typedef struct {
    int32_t  pid;
    int32_t  reply_fd;
    uint32_t volume;
    uint32_t uid;
    bool     mount_after;
} job_t;

static job_t g_jobs[JOBS_MAX];
static int32_t g_reply_fd = -1;
static uint32_t g_uid;

static broker_result_t answer(int32_t rc)
{
    if (rc >= 0) return BROKER_DONE;
    return rc == ERROR_BUSY ? BROKER_BUSY : BROKER_FAILED;
}

void storage_begin(int32_t reply_fd, uint32_t uid)
{
    g_reply_fd = reply_fd;
    g_uid = uid;
}

static int32_t start_tool(const char *task, const volume_info_t *volume, const char *fs_type,
                          const char *label)
{
    char command[64], type[32], name[80], owner[24], device[48], target[64];
    snprintf(command, sizeof(command), TOOL_SCRIPT "%s", task);
    snprintf(type, sizeof(type), "TYPE=%s", fs_type);
    snprintf(name, sizeof(name), "LABEL=%s", label);
    snprintf(owner, sizeof(owner), "OWNER=%u", (unsigned)g_uid);
    snprintf(target, sizeof(target), "TARGET=" VOLUME_ROOT "%s", volume->name);
    if ((volume->flags & VOLUME_FLAG_WHOLE_DISK) != 0u) {
        snprintf(device, sizeof(device), "DEVICE=/dev/disk%u", (unsigned)volume->disk);
    } else {
        snprintf(device, sizeof(device), "DEVICE=/dev/disk%up%u", (unsigned)volume->disk,
                 (unsigned)volume->partition);
    }
    const char *const environment[] = {type, name, owner, device, target, NULL};
    return process_spawn_with_env(TOOL_SHELL, command, environment);
}

static broker_result_t tool_result(int32_t status)
{
    switch (status) {
    case 0:             return BROKER_DONE;
    case TOOL_REPAIRED: return BROKER_REPAIRED;
    case TOOL_BUSY:     return BROKER_BUSY;
    default:            return BROKER_FAILED;
    }
}

static broker_result_t run_tool(const char *task, const volume_info_t *volume)
{
    const int32_t pid = start_tool(task, volume, volume->fs_type, volume->label);
    const uint64_t deadline = get_uptime_ms() + TOOL_WAIT_MS;
    int32_t status = 0;
    if (pid < 0) return BROKER_FAILED;
    while (process_waitpid(pid, &status, WAIT_NO_HANG) != pid) {
        if (get_uptime_ms() > deadline) return BROKER_FAILED;
        sleep_ms(10);
    }
    return tool_result(status);
}

static broker_result_t start_job(const char *task, const volume_info_t *volume,
                                 const char *fs_type, const char *label, bool mount_after)
{
    for (uint32_t i = 0; i < JOBS_MAX; ++i) {
        job_t *job = &g_jobs[i];
        if (job->pid != 0) continue;
        const int32_t pid = start_tool(task, volume, fs_type, label);
        if (pid <= 0) return BROKER_FAILED;
        *job = (job_t){.pid = pid, .reply_fd = g_reply_fd, .volume = volume->id, .uid = g_uid,
                       .mount_after = mount_after};
        return BROKER_WORKING;
    }
    return BROKER_BUSY;
}

static bool is_worked_on(uint32_t id)
{
    bool found = false;
    for (uint32_t i = 0; i < JOBS_MAX; ++i) {
        found = found || (g_jobs[i].pid != 0 && g_jobs[i].volume == id);
    }
    return found;
}

void storage_poll(void)
{
    for (uint32_t i = 0; i < JOBS_MAX; ++i) {
        job_t *job = &g_jobs[i];
        int32_t status = 0;
        if (job->pid == 0 || process_waitpid(job->pid, &status, WAIT_NO_HANG) != job->pid) continue;
        const job_t done = *job;
        uint32_t result = tool_result(status);
        memset(job, 0, sizeof(*job));
        g_uid = done.uid;
        if (done.mount_after) {
            const broker_result_t mounted = storage_mount(done.volume);
            if (result == BROKER_DONE) result = mounted;
        }
        (void)unix_socket_send(done.reply_fd, &result, sizeof(result));
        (void)unix_socket_close(done.reply_fd);
    }
}

static bool find(uint32_t id, volume_info_t *out)
{
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    bool found = false;
    const int32_t count = list != NULL ? volume_list(list, VOLUME_LIST_MAX) : 0;
    for (int32_t i = 0; i < count && !found; ++i) {
        found = list[i].id == id;
        if (found) *out = list[i];
    }
    free(list);
    return found;
}

broker_result_t storage_mount(uint32_t id)
{
    volume_info_t volume;
    if (!find(id, &volume) || (volume.flags & (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI)) != 0u) {
        return BROKER_FAILED;
    }
    if ((volume.flags & VOLUME_FLAG_MOUNTED) != 0u) return BROKER_DONE;
    if (is_worked_on(id)) return BROKER_BUSY;
    return (volume.flags & VOLUME_FLAG_FOREIGN) != 0u ? run_tool("mount", &volume)
                                                      : answer(volume_mount(id));
}

broker_result_t storage_eject(uint32_t id)
{
    volume_info_t volume;
    if (!find(id, &volume)) return BROKER_FAILED;
    if (is_worked_on(id)) return BROKER_BUSY;
    if ((volume.flags & VOLUME_FLAG_MOUNTED) == 0u) return BROKER_DONE;
    return (volume.flags & VOLUME_FLAG_FOREIGN) != 0u ? run_tool("eject", &volume)
                                                      : answer(volume_unmount(id));
}

static broker_result_t release(uint32_t id)
{
    volume_info_t volume;
    const uint32_t kept = VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI;
    if (!find(id, &volume) || (volume.flags & kept) != 0u) return BROKER_FAILED;
    return storage_eject(id);
}

static broker_result_t release_disk(uint32_t disk)
{
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    if (list == NULL) return BROKER_FAILED;
    const int32_t count = volume_list(list, VOLUME_LIST_MAX);
    broker_result_t result = count > 0 ? BROKER_DONE : BROKER_FAILED;
    for (int32_t i = 0; i < count; ++i) {
        if (list[i].disk == disk && (list[i].flags & VOLUME_FLAG_SYSTEM) != 0u) {
            result = BROKER_FAILED;
        }
    }
    for (int32_t i = 0; i < count && result == BROKER_DONE; ++i) {
        if (list[i].disk == disk) result = storage_eject(list[i].id);
    }
    free(list);
    return result;
}

broker_result_t storage_format(uint32_t id, const char *fs_type, const char *label)
{
    volume_info_t volume;
    const broker_result_t released = release(id);
    if (released != BROKER_DONE) return released;
    if (!find(id, &volume)) return BROKER_FAILED;
    if ((volume.flags & VOLUME_FLAG_WHOLE_DISK) == 0u) {
        (void)disk_table_mark_data(volume.disk, volume.first_sector);
    }
    if (strcmp(fs_type, "ntfs") == 0 || strcmp(fs_type, "ext4") == 0) {
        return start_job("format", &volume, fs_type, label, true);
    }
    const broker_result_t done = answer(volume_format(id, fs_type, label));
    return done == BROKER_DONE ? answer(volume_mount(id)) : done;
}

broker_result_t storage_check(uint32_t id)
{
    volume_info_t volume;
    if (!find(id, &volume)) return BROKER_FAILED;
    const bool mounted = (volume.flags & VOLUME_FLAG_MOUNTED) != 0u;
    const broker_result_t released = release(id);
    if (released != BROKER_DONE) return released;
    return start_job("check", &volume, volume.fs_type, volume.label, mounted);
}

static broker_result_t format_new(uint32_t disk, uint64_t first, const char *fs_type,
                                  const char *label)
{
    if (volume_rescan(LEAVE_UNMOUNTED) < 0) return BROKER_FAILED;
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    const int32_t count = list != NULL ? volume_list(list, VOLUME_LIST_MAX) : 0;
    broker_result_t result = BROKER_FAILED;
    for (int32_t i = 0; i < count; ++i) {
        if (list[i].disk == disk && list[i].first_sector == first) {
            result = storage_format(list[i].id, fs_type, label);
        }
    }
    free(list);
    return result;
}

broker_result_t storage_erase_disk(uint32_t disk, const char *fs_type, const char *label)
{
    const broker_result_t released = release_disk(disk);
    uint64_t first = 0u;
    if (released != BROKER_DONE) return released;
    if (!disk_table_erase(disk) || !disk_table_add(disk, DISK_TABLE_ALL_FREE, &first)) {
        (void)volume_rescan(MOUNT_FOUND);
        return BROKER_FAILED;
    }
    return format_new(disk, first, fs_type, label);
}

broker_result_t storage_add_partition(uint32_t disk, uint64_t megabytes, const char *fs_type,
                                      const char *label)
{
    uint64_t first = 0u;
    if (megabytes > UINT64_MAX / SECTORS_PER_MB ||
        !disk_table_add(disk, megabytes * SECTORS_PER_MB, &first)) {
        return BROKER_FAILED;
    }
    return format_new(disk, first, fs_type, label);
}

broker_result_t storage_remove_partition(uint32_t id)
{
    volume_info_t volume;
    if (!find(id, &volume) || (volume.flags & VOLUME_FLAG_WHOLE_DISK) != 0u) {
        return BROKER_FAILED;
    }
    const broker_result_t released = release(id);
    if (released != BROKER_DONE) return released;
    const bool removed = disk_table_remove(volume.disk, volume.first_sector);
    return volume_rescan(MOUNT_FOUND) >= 0 && removed ? BROKER_DONE : BROKER_FAILED;
}
