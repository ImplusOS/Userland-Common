#include "Snapshots.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "Process.h"
#include "Settings.h"
#include "StorageServer.h"
#include "TimeZone.h"
#include "Volume.h"

#define OWN_PATH         "/Userland/com.ImplusOS.loginui/com.ImplusOS.loginui.ELF"
#define RESTORE_ARGUMENT "restore-snapshot "
#define NAME_BASE_MAX    16u
#define NAME_WITHOUT     "disk"
#define KEPT_PERCENT     20u
#define INSIDE_TYPE      "ext4"
#define ERROR_BUSY       (-16)
#define ERROR_NO_SPACE   (-28)
#define EXIT_FAILED      1
#define EXIT_BUSY        4

static broker_result_t answer(int32_t rc)
{
    if (rc >= 0) return BROKER_DONE;
    if (rc == ERROR_NO_SPACE) return BROKER_NO_ROOM;
    return rc == ERROR_BUSY ? BROKER_BUSY : BROKER_FAILED;
}

bool snapshots_restore_as(const char *argument)
{
    if (strncmp(argument, RESTORE_ARGUMENT, sizeof(RESTORE_ARGUMENT) - 1u) != 0) return false;
    const char *id = argument + sizeof(RESTORE_ARGUMENT) - 1u;
    const int32_t rc = volume_snapshot_restore((uint32_t)strtoul(id, NULL, 10));
    process_exit(rc >= 0 ? 0 : rc == ERROR_BUSY ? EXIT_BUSY : EXIT_FAILED);
    return true;
}

static bool is_plain(char c)
{
    return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9') ||
           c == '_' || c == '-';
}

static void choose_name(const volume_info_t *volume, char out[VOLUME_NAME_MAX])
{
    char base[NAME_BASE_MAX], when[VOLUME_NAME_MAX];
    size_t length = 0u;
    const time_t now = time(NULL);
    struct tm local;
    desktop_settings_t machine;
    for (const char *s = volume->name; *s != '\0' && length + 1u < sizeof(base); ++s) {
        if (is_plain(*s) && (length != 0u || *s != '-')) base[length++] = *s;
    }
    base[length] = '\0';
    if (length == 0u || strncmp(base, "snapshot", 8u) == 0 || strncmp(base, "pvmove", 6u) == 0) {
        snprintf(base, sizeof(base), NAME_WITHOUT);
    }
    memset(&local, 0, sizeof(local));
    memset(&machine, 0, sizeof(machine));
    (void)settings_load_machine(&machine);
    (void)timezone_local(settings_timezone_rule(&machine), now, &local);
    (void)strftime(when, sizeof(when), "%Y%m%d-%H%M%S", &local);
    snprintf(out, VOLUME_NAME_MAX, "%s-%s", base, when);
}

broker_result_t snapshots_add(uint32_t id)
{
    volume_info_t volume;
    char name[VOLUME_NAME_MAX];
    if (!storage_find(id, &volume) || (volume.flags & VOLUME_FLAG_CAN_SNAPSHOT) == 0u) {
        return BROKER_FAILED;
    }
    const bool mounted = (volume.flags & VOLUME_FLAG_MOUNTED) != 0u;
    const broker_result_t released = storage_release(id);
    if (released != BROKER_DONE) return released;
    choose_name(&volume, name);
    const broker_result_t result = answer(volume_snapshot(id, name));
    const broker_result_t mounted_again = mounted ? storage_mount(id) : BROKER_DONE;
    return result != BROKER_DONE ? result : mounted_again;
}

broker_result_t snapshots_remove(uint32_t id)
{
    const broker_result_t released = storage_release(id);
    return released == BROKER_DONE ? answer(volume_snapshot_remove(id)) : released;
}

broker_result_t snapshots_restore(uint32_t id)
{
    volume_info_t origin;
    char argument[48];
    const int32_t origin_id = volume_snapshot_origin(id);
    if (origin_id < 0 || !storage_find((uint32_t)origin_id, &origin)) return BROKER_FAILED;
    const bool mounted = (origin.flags & VOLUME_FLAG_MOUNTED) != 0u;
    broker_result_t released = storage_release(id);
    if (released == BROKER_DONE) released = storage_release(origin.id);
    if (released != BROKER_DONE) return released;
    snprintf(argument, sizeof(argument), RESTORE_ARGUMENT "%u", (unsigned)id);
    return storage_follow(process_spawn_with_arg(OWN_PATH, argument), origin.id, mounted);
}

broker_result_t snapshots_format(uint32_t id, const char *label)
{
    const int32_t disk = volume_make_group(id, KEPT_PERCENT);
    return disk < 0 ? answer(disk) : storage_format_disk((uint32_t)disk, INSIDE_TYPE, label);
}
