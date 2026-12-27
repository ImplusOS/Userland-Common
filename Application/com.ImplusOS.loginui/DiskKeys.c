#include "DiskKeys.h"

#include <stdlib.h>
#include <string.h>

#include "LuksDisk.h"
#include "Process.h"

typedef struct {
    volume_info_t volume;
    luks_disk_t   disk;
    luks_device_t device;
    luks_header_t header;
    volume_key_t  key;
} work_t;

static broker_result_t explain(luks_status_t status)
{
    switch (status) {
    case LUKS_OK:            return BROKER_DONE;
    case LUKS_WRONG_KEY:     return BROKER_WRONG_KEY;
    case LUKS_NOT_LUKS:
    case LUKS_NOT_SUPPORTED: return BROKER_UNSUPPORTED;
    default:                 return BROKER_FAILED;
    }
}

static bool find(uint32_t id, volume_info_t *out)
{
    volume_info_t *list = malloc(sizeof(*list) * VOLUME_LIST_MAX);
    const int32_t count = list != NULL ? volume_list(list, VOLUME_LIST_MAX) : 0;
    bool found = false;
    for (int32_t i = 0; i < count && !found; ++i) {
        found = list[i].id == id && strcmp(list[i].fs_type, VOLUME_ENCRYPTED) == 0;
        if (found) *out = list[i];
    }
    free(list);
    return found;
}

static broker_result_t change(work_t *work, const char *old_passphrase,
                              const char *new_passphrase)
{
    const luks_secret_t old_secret = {old_passphrase, strlen(old_passphrase)};
    const luks_secret_t new_secret = {new_passphrase, strlen(new_passphrase)};
    luks_kdf_t kdf;
    int32_t old_slot = -1;
    luks_disk_open(&work->disk, &work->volume, &work->device);
    luks_status_t status = luks_read(&work->device, &work->header);
    if (status != LUKS_OK) return explain(status);
    if (!work->header.can_rewrite) return BROKER_UNSUPPORTED;
    status = luks_open(&work->device, &work->header, &old_secret, &work->key, &old_slot);
    if (status != LUKS_OK) return explain(status);
    luks_choose_kdf(&kdf, luks_disk_free_memory(), get_uptime_ms);
    const int32_t slot = luks_add_slot(&work->device, &work->header, &work->key, &kdf,
                                       &new_secret, luks_disk_random);
    if (slot < 0) return explain((luks_status_t)slot);
    status = luks_open_slot(&work->device, &work->header, (uint32_t)slot, &new_secret,
                            &work->key);
    if (status != LUKS_OK) return BROKER_FAILED;
    return explain(luks_remove_slot(&work->device, &work->header, (uint32_t)old_slot,
                                    luks_disk_random));
}

broker_result_t disk_keys_change(uint32_t volume, const char *old_passphrase,
                                 const char *new_passphrase)
{
    if (old_passphrase[0] == '\0' || new_passphrase[0] == '\0') return BROKER_WRONG_KEY;
    work_t *work = calloc(1u, sizeof(*work));
    if (work == NULL) return BROKER_FAILED;
    const broker_result_t result = find(volume, &work->volume)
                                       ? change(work, old_passphrase, new_passphrase)
                                       : BROKER_FAILED;
    luks_forget(work, sizeof(*work));
    free(work);
    return result;
}
