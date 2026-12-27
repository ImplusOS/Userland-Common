#include "DiskUnlock.h"

#include <stdlib.h>
#include <string.h>

#include "../API/Source/DiskTpm.h"
#include "../API/Source/File.h"
#include "../API/Source/LuksDisk.h"
#include "../API/Source/Process.h"
#include "../API/Source/Serial.h"
#include "../API/Source/Time.h"

#define SETTINGS_PATH   "/BootManager/encrypted.conf"
#define SETTINGS_MAX    512u
#define PASSPHRASE_MAX  256u
#define FILESYSTEM_NAME "fat32"
#define RETRY_MS        500u
#define RESTART_MS      10000u

typedef struct {
    char            uuid[LUKS_UUID_MAX];
    keymap_layout_t layout;
} unlock_settings_t;

typedef struct {
    volume_info_t volume;
    luks_disk_t   disk;
    luks_device_t device;
    luks_header_t header;
} unlock_target_t;

static void copy_value(const char *text, const char *name, char *out, size_t capacity)
{
    out[0] = '\0';
    const char *at = strstr(text, name);
    if (at == NULL) {
        return;
    }
    at += strlen(name);
    size_t length = 0u;
    while (at[length] > ' ' && length + 1u < capacity) {
        out[length] = at[length];
        length++;
    }
    out[length] = '\0';
}

static bool read_settings(unlock_settings_t *settings)
{
    char text[SETTINGS_MAX];
    char layout[16];
    const int32_t file = file_open(SETTINGS_PATH, 0u);
    if (file < 0) {
        return false;
    }
    const int64_t length = file_read(file, text, sizeof(text) - 1u);
    file_close(file);
    if (length <= 0) {
        return false;
    }
    text[length] = '\0';
    copy_value(text, "luks=", settings->uuid, sizeof(settings->uuid));
    copy_value(text, "keymap=", layout, sizeof(layout));
    settings->layout = keymap_from_name(layout);
    return settings->uuid[0] != '\0';
}

bool disk_unlock_is_needed(void)
{
    unlock_settings_t settings;
    return read_settings(&settings);
}

static bool find_target(const unlock_settings_t *settings, unlock_target_t *target)
{
    static volume_info_t volumes[VOLUME_LIST_MAX];
    const int32_t count = volume_list(volumes, VOLUME_LIST_MAX);
    for (int32_t i = 0; i < count; ++i) {
        if (strcmp(volumes[i].fs_type, VOLUME_ENCRYPTED) != 0) {
            continue;
        }
        target->volume = volumes[i];
        luks_disk_open(&target->disk, &target->volume, &target->device);
        if (luks_read(&target->device, &target->header) == LUKS_OK &&
            strcmp(target->header.uuid, settings->uuid) == 0) {
            return true;
        }
    }
    return false;
}

static int32_t enter(const unlock_target_t *target, const volume_key_t *key)
{
    static volume_info_t volumes[VOLUME_LIST_MAX];
    const int32_t disk = volume_unlock(target->volume.id, key);
    if (disk < 0) {
        return disk;
    }
    const int32_t count = volume_list(volumes, VOLUME_LIST_MAX);
    for (int32_t i = 0; i < count; ++i) {
        if (volumes[i].disk == (uint32_t)disk &&
            strcmp(volumes[i].fs_type, FILESYSTEM_NAME) == 0) {
            return volume_make_root(volumes[i].id);
        }
    }
    return -1;
}

static const char *explain(luks_status_t status)
{
    switch (status) {
        case LUKS_WRONG_KEY: return "パスフレーズが違います / Wrong passphrase";
        case LUKS_NO_MEMORY: return "メモリが足りません / Not enough memory";
        case LUKS_IO_ERROR:  return "ディスクを読めません / The disk cannot be read";
        default:             return "この形式は開けません / Format not supported";
    }
}

static void ask_until_open(const disk_unlock_screen_t *screen, unlock_settings_t *settings,
                           const unlock_target_t *target, const char *status, volume_key_t *key)
{
    char passphrase[PASSPHRASE_MAX];
    for (;;) {
        screen->ask(passphrase, sizeof(passphrase), status, &settings->layout);
        screen->tell("確認しています / Checking");
        const luks_secret_t secret = { passphrase, strlen(passphrase) };
        const luks_status_t result = luks_open(&target->device, &target->header, &secret, key,
                                               NULL);
        luks_forget(passphrase, sizeof(passphrase));
        if (result == LUKS_OK) {
            return;
        }
        status = explain(result);
    }
}

static void open_target(const disk_unlock_screen_t *screen, unlock_settings_t *settings,
                        unlock_target_t *target, volume_key_t *key)
{
    if (!disk_tpm_is_set(&target->header)) {
        ask_until_open(screen, settings, target, "", key);
        return;
    }
    screen->tell("ディスクを開いています / Opening the disk");
    if (disk_tpm_open(&target->device, &target->header, key) == LUKS_OK) {
        serial_write_string("[init] the TPM opened the disk\n");
        return;
    }
    serial_write_string("[init] the TPM did not open the disk\n");
    ask_until_open(screen, settings, target,
                   "起動の構成が変わりました / The start configuration has changed", key);
    if (disk_tpm_is_usable() && disk_tpm_set(&target->device, &target->header, key)) {
        serial_write_string("[init] the TPM holds a new key\n");
    }
}

void disk_unlock_run(const disk_unlock_screen_t *screen)
{
    static unlock_target_t target;
    unlock_settings_t settings;
    volume_key_t key;
    if (!read_settings(&settings)) {
        return;
    }
    while (!find_target(&settings, &target)) {
        screen->tell("暗号化ディスクを待っています / Waiting for the encrypted disk");
        sleep_ms(RETRY_MS);
        (void)volume_rescan(0u);
    }
    open_target(screen, &settings, &target, &key);
    if (disk_tpm_is_usable() && !disk_tpm_end_start()) {
        serial_write_string("[init] the TPM could not be told that the start is over\n");
    }
    const int32_t rc = enter(&target, &key);
    luks_forget(&key, sizeof(key));
    if (rc < 0) {
        serial_write_string("[init] the encrypted system could not be started\n");
        screen->tell("システムを開始できません / The system cannot be started");
        sleep_ms(RESTART_MS);
        system_reboot();
    }
    serial_write_string("[init] the system disk is open\n");
}
