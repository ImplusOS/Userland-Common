#include "StorageServer.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "DiskTable.h"
#include "File.h"
#include "Process.h"
#include "Snapshots.h"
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
#define TOOL_WRONG_KEY  5
#define TOOL_NOT_KNOWN  6
#define ANSWER_MAX      512u
#define LET_GO_MS       2000u
#define GIVE_EVERY_MS   1000u
#define MODE_KEPT       0u
#define ENCRYPTED_TYPE  "ext4"
#define WAIT_NO_HANG    1
#define JOBS_MAX        4u

typedef enum {
    AFTER_NOTHING = 0,
    AFTER_MOUNT,
    AFTER_UNLOCK,
    AFTER_UNLOCK_AND_FORMAT,
} after_t;

typedef struct {
    int32_t  pid;
    int32_t  reply_fd;
    uint32_t volume;
    uint32_t uid;
    after_t  after;
    int32_t  key_fd;
    char     label[BROKER_LABEL_MAX];
} job_t;

static job_t g_jobs[JOBS_MAX];
static int32_t g_reply_fd = -1;
static uint32_t g_uid;
static const char *g_passphrase = "";

static const int32_t g_no_stdio[3] = {-1, -1, -1};

static broker_result_t answer(int32_t rc)
{
    if (rc >= 0) return BROKER_DONE;
    return rc == ERROR_BUSY ? BROKER_BUSY : BROKER_FAILED;
}

void storage_begin(int32_t reply_fd, uint32_t uid, const char *passphrase)
{
    g_passphrase = passphrase;
    g_reply_fd = reply_fd;
    g_uid = uid;
}

static int32_t start_tool(const char *task, const volume_info_t *volume, const char *fs_type,
                          const char *label, const int32_t stdio[3])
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
    return process_spawn_with_stdio(TOOL_SHELL, command, environment, stdio);
}

static broker_result_t tool_result(int32_t status)
{
    switch (status) {
    case 0:             return BROKER_DONE;
    case TOOL_REPAIRED: return BROKER_REPAIRED;
    case TOOL_BUSY:     return BROKER_BUSY;
    case TOOL_WRONG_KEY: return BROKER_WRONG_KEY;
    case TOOL_NOT_KNOWN: return BROKER_UNSUPPORTED;
    default:            return BROKER_FAILED;
    }
}

static broker_result_t run_tool(const char *task, const volume_info_t *volume)
{
    const int32_t pid = start_tool(task, volume, volume->fs_type, volume->label, g_no_stdio);
    const uint64_t deadline = get_uptime_ms() + TOOL_WAIT_MS;
    int32_t status = 0;
    if (pid < 0) return BROKER_FAILED;
    while (process_waitpid(pid, &status, WAIT_NO_HANG) != pid) {
        if (get_uptime_ms() > deadline) return BROKER_FAILED;
        sleep_ms(10);
    }
    return tool_result(status);
}

static job_t *free_job(void)
{
    for (uint32_t i = 0; i < JOBS_MAX; ++i) {
        if (g_jobs[i].pid == 0) return &g_jobs[i];
    }
    return NULL;
}

broker_result_t storage_follow(int32_t pid, uint32_t volume, bool mount_after)
{
    job_t *job = free_job();
    if (pid <= 0) return BROKER_FAILED;
    if (job == NULL) {
        (void)process_kill(pid);
        return BROKER_BUSY;
    }
    *job = (job_t){.pid = pid, .reply_fd = g_reply_fd, .volume = volume, .uid = g_uid,
                   .after = mount_after ? AFTER_MOUNT : AFTER_NOTHING, .key_fd = -1};
    return BROKER_WORKING;
}

static broker_result_t start_job(const char *task, const volume_info_t *volume,
                                 const char *fs_type, const char *label, bool mount_after)
{
    if (free_job() == NULL) return BROKER_BUSY;
    return storage_follow(start_tool(task, volume, fs_type, label, g_no_stdio), volume->id,
                          mount_after);
}

static broker_result_t start_key_job(const char *task, const volume_info_t *volume,
                                     const char *label, after_t after)
{
    job_t *job = free_job();
    int32_t secret[2], key[2];
    if (job == NULL) return BROKER_BUSY;
    if (g_passphrase[0] == '\0' || strchr(g_passphrase, '\n') != NULL) return BROKER_WRONG_KEY;
    if (file_pipe(secret) != 0) return BROKER_FAILED;
    if (file_pipe(key) != 0) {
        (void)file_close(secret[0]);
        (void)file_close(secret[1]);
        return BROKER_FAILED;
    }
    (void)file_write(secret[1], g_passphrase, strlen(g_passphrase));
    (void)file_write(secret[1], "\n", 1u);
    const int32_t stdio[3] = {secret[0], key[1], -1};
    const int32_t pid = start_tool(task, volume, volume->fs_type, label, stdio);
    (void)file_close(secret[0]);
    (void)file_close(secret[1]);
    (void)file_close(key[1]);
    if (pid <= 0) {
        (void)file_close(key[0]);
        return BROKER_FAILED;
    }
    *job = (job_t){.pid = pid, .reply_fd = g_reply_fd, .volume = volume->id, .uid = g_uid,
                   .after = after, .key_fd = key[0]};
    snprintf(job->label, sizeof(job->label), "%s", label);
    return BROKER_WORKING;
}

static bool is_worked_on(uint32_t id)
{
    bool found = false;
    for (uint32_t i = 0; i < JOBS_MAX; ++i) {
        found = found || (g_jobs[i].pid != 0 && g_jobs[i].volume == id);
    }
    return found;
}

bool storage_find(uint32_t id, volume_info_t *out)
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
    if (!storage_find(id, &volume) || (volume.flags & (VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI)) != 0u) {
        return BROKER_FAILED;
    }
    if ((volume.flags & VOLUME_FLAG_MOUNTED) != 0u) return BROKER_DONE;
    if (is_worked_on(id)) return BROKER_BUSY;
    return (volume.flags & VOLUME_FLAG_FOREIGN) != 0u ? run_tool("mount", &volume)
                                                      : answer(volume_mount(id));
}

static broker_result_t unmount(uint32_t id)
{
    volume_info_t volume;
    if (!storage_find(id, &volume)) return BROKER_FAILED;
    if (is_worked_on(id)) return BROKER_BUSY;
    if ((volume.flags & VOLUME_FLAG_MOUNTED) == 0u) return BROKER_DONE;
    return (volume.flags & VOLUME_FLAG_FOREIGN) != 0u ? run_tool("eject", &volume)
                                                      : answer(volume_unmount(id));
}

static int32_t lock_when_free(uint32_t id, bool foreign)
{
    const uint64_t deadline = get_uptime_ms() + LET_GO_MS;
    int32_t rc = volume_lock(id);
    while (rc == ERROR_BUSY && foreign && get_uptime_ms() < deadline) {
        sleep_ms(20);
        rc = volume_lock(id);
    }
    return rc;
}

static broker_result_t close_encrypted(const volume_info_t *encrypted)
{
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    if (list == NULL) return BROKER_FAILED;
    const int32_t count = volume_list(list, VOLUME_LIST_MAX);
    broker_result_t result = BROKER_DONE;
    bool foreign = false;
    for (int32_t i = 0; i < count && result == BROKER_DONE; ++i) {
        if (volume_enclosing(list[i].id) == (int32_t)encrypted->id) {
            foreign = foreign || (list[i].flags & VOLUME_FLAG_FOREIGN) != 0u;
            result = unmount(list[i].id);
        }
    }
    free(list);
    return result == BROKER_DONE ? answer(lock_when_free(encrypted->id, foreign))
                                 : result;
}

broker_result_t storage_eject(uint32_t id)
{
    volume_info_t volume;
    if (!storage_find(id, &volume)) return BROKER_FAILED;
    if ((volume.flags & VOLUME_FLAG_UNLOCKED) != 0u) return close_encrypted(&volume);
    const broker_result_t result = unmount(id);
    if (result == BROKER_DONE) {
        (void)lock_when_free(id, (volume.flags & VOLUME_FLAG_FOREIGN) != 0u);
    }
    return result;
}

broker_result_t storage_release(uint32_t id)
{
    volume_info_t volume;
    const uint32_t kept = VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI;
    if (!storage_find(id, &volume) || (volume.flags & kept) != 0u) return BROKER_FAILED;
    return (volume.flags & VOLUME_FLAG_UNLOCKED) != 0u ? close_encrypted(&volume) : unmount(id);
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
        if (list[i].disk == disk) result = storage_release(list[i].id);
    }
    free(list);
    return result;
}

broker_result_t storage_format(uint32_t id, const char *fs_type, const char *label)
{
    volume_info_t volume;
    const broker_result_t released = storage_release(id);
    if (released != BROKER_DONE) return released;
    if (!storage_find(id, &volume)) return BROKER_FAILED;
    if ((volume.flags & VOLUME_FLAG_WHOLE_DISK) == 0u) {
        (void)disk_table_mark_data(volume.disk, volume.first_sector);
    }
    if (strcmp(fs_type, VOLUME_ENCRYPTED) == 0) {
        return start_key_job("encrypt", &volume, label, AFTER_UNLOCK_AND_FORMAT);
    }
    if (strcmp(fs_type, VOLUME_WITH_SNAPSHOTS) == 0) return snapshots_format(id, label);
    if (strcmp(fs_type, "ntfs") == 0 || strcmp(fs_type, "ext4") == 0) {
        return start_job("format", &volume, fs_type, label, true);
    }
    const broker_result_t done = answer(volume_format(id, fs_type, label));
    return done == BROKER_DONE ? answer(volume_mount(id)) : done;
}

broker_result_t storage_unlock(uint32_t id)
{
    volume_info_t volume;
    if (!storage_find(id, &volume) || (volume.flags & VOLUME_FLAG_NEEDS_KEY) == 0u) return BROKER_FAILED;
    if ((volume.flags & VOLUME_FLAG_UNLOCKED) != 0u) return BROKER_DONE;
    if (is_worked_on(id)) return BROKER_BUSY;
    return start_key_job("unlock", &volume, volume.label, AFTER_UNLOCK);
}

broker_result_t storage_check(uint32_t id)
{
    volume_info_t volume;
    if (!storage_find(id, &volume)) return BROKER_FAILED;
    const bool mounted = (volume.flags & VOLUME_FLAG_MOUNTED) != 0u;
    const broker_result_t released = storage_release(id);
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
    if (!storage_find(id, &volume) || (volume.flags & VOLUME_FLAG_WHOLE_DISK) != 0u) {
        return BROKER_FAILED;
    }
    const broker_result_t released = storage_release(id);
    if (released != BROKER_DONE) return released;
    const bool removed = disk_table_remove(volume.disk, volume.first_sector);
    return volume_rescan(MOUNT_FOUND) >= 0 && removed ? BROKER_DONE : BROKER_FAILED;
}

static uint32_t digit_value(char c)
{
    const char *const digits = "0123456789abcdef";
    const char *at = c != '\0' ? strchr(digits, c) : NULL;
    return at != NULL ? (uint32_t)(at - digits) : 16u;
}

static bool parse_key(const char *text, volume_key_t *out)
{
    char *rest = NULL;
    out->offset_bytes = strtoull(text, &rest, 10);
    out->length_bytes = strtoull(rest, &rest, 10);
    out->unit_bytes = (uint32_t)strtoul(rest, &rest, 10);
    out->cipher = (uint32_t)strtoul(rest, &rest, 10);
    out->flags = (uint32_t)strtoul(rest, &rest, 10);
    out->start_offset = strtoull(rest, &rest, 10);
    out->start_bytes = strtoull(rest, &rest, 10);
    for (uint32_t i = 0; i < VOLUME_KEY_HIDDEN_MAX; ++i) {
        out->hidden_offset[i] = strtoull(rest, &rest, 10);
    }
    out->hidden_bytes = strtoull(rest, &rest, 10);
    while (*rest == ' ') ++rest;
    while (digit_value(rest[0]) < 16u && digit_value(rest[1]) < 16u) {
        if (out->key_bytes == VOLUME_KEY_MAX) return false;
        out->key[out->key_bytes++] = (uint8_t)(digit_value(rest[0]) << 4 | digit_value(rest[1]));
        rest += 2;
    }
    return out->key_bytes != 0u && *rest == '\n';
}

static void wipe(void *data, size_t size)
{
    volatile uint8_t *bytes = data;
    while (size != 0u) bytes[--size] = 0u;
}

static bool read_key(int32_t fd, volume_key_t *out)
{
    char text[ANSWER_MAX];
    size_t length = 0u;
    int64_t got;
    memset(text, 0, sizeof(text));
    while (length < sizeof(text) - 1u &&
           (got = file_read(fd, text + length, sizeof(text) - 1u - length)) > 0) {
        length += (size_t)got;
    }
    memset(out, 0, sizeof(*out));
    const bool good = parse_key(text, out);
    wipe(text, sizeof(text));
    return good;
}

broker_result_t storage_format_disk(uint32_t disk, const char *fs_type, const char *label)
{
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    const int32_t count = list != NULL ? volume_list(list, VOLUME_LIST_MAX) : 0;
    broker_result_t result = BROKER_FAILED;
    for (int32_t i = 0; i < count; ++i) {
        if (list[i].disk == disk) {
            result = start_job("format", &list[i], fs_type, label, true);
        }
    }
    free(list);
    return result;
}

static broker_result_t mount_new(const volume_info_t *before, int32_t count_before)
{
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    const int32_t count = list != NULL ? volume_list(list, VOLUME_LIST_MAX) : 0;
    broker_result_t result = BROKER_DONE;
    for (int32_t i = 0; i < count; ++i) {
        bool known = (list[i].flags & VOLUME_FLAG_CAN_MOUNT) == 0u;
        for (int32_t k = 0; k < count_before && !known; ++k) known = before[k].id == list[i].id;
        if (!known && storage_mount(list[i].id) != BROKER_DONE) result = BROKER_FAILED;
    }
    free(list);
    return result;
}

static broker_result_t use_key(const job_t *done, broker_result_t result)
{
    volume_key_t key;
    const bool good = read_key(done->key_fd, &key);
    volume_info_t *before = malloc(sizeof(*before) * VOLUME_LIST_MAX);
    const int32_t count = before != NULL ? volume_list(before, VOLUME_LIST_MAX) : 0;
    (void)file_close(done->key_fd);
    if (result == BROKER_DONE) {
        const int32_t disk = good ? volume_unlock(done->volume, &key) : -1;
        result = answer(disk);
        if (disk >= 0) {
            g_reply_fd = done->reply_fd;
            result = done->after == AFTER_UNLOCK_AND_FORMAT
                         ? storage_format_disk((uint32_t)disk, ENCRYPTED_TYPE, done->label)
                         : mount_new(before, count);
        }
    }
    wipe(&key, sizeof(key));
    free(before);
    return result;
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
        if (done.after == AFTER_MOUNT) {
            const broker_result_t mounted = storage_mount(done.volume);
            if (result == BROKER_DONE) result = mounted;
        } else if (done.after != AFTER_NOTHING) {
            result = use_key(&done, (broker_result_t)result);
            if (result == BROKER_WORKING) continue;
        }
        (void)unix_socket_send(done.reply_fd, &result, sizeof(result));
        (void)unix_socket_close(done.reply_fd);
    }
}

void storage_give_volumes(uint32_t uid)
{
    static volume_info_t list[VOLUME_LIST_MAX];
    static uint64_t given_ms;
    const uint32_t kept = VOLUME_FLAG_SYSTEM | VOLUME_FLAG_EFI;
    const uint64_t now = get_uptime_ms();
    if (given_ms != 0u && now - given_ms < GIVE_EVERY_MS) return;
    given_ms = now;
    const int32_t count = volume_list(list, VOLUME_LIST_MAX);
    for (int32_t i = 0; i < count; ++i) {
        const volume_info_t *volume = &list[i];
        const bool has_owners = strncmp(volume->fs_type, "fat", 3u) != 0 &&
                                strcmp(volume->fs_type, "exfat") != 0;
        char path[sizeof(volume->name) + sizeof(VOLUME_ROOT)];
        if (has_owners || (volume->flags & VOLUME_FLAG_MOUNTED) == 0u ||
            (volume->flags & kept) != 0u) continue;
        snprintf(path, sizeof(path), VOLUME_ROOT "%s", volume->name);
        (void)file_set_owner(path, uid, uid, MODE_KEPT);
    }
}
