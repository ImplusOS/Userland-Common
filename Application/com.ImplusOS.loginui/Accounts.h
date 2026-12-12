#pragma once

#include <stdbool.h>
#include <stddef.h>
#include <stdint.h>

/*
 * The accounts the login screen knows, and what signing one in sets up.
 *
 * The store is a text file, one "name:salt_hex:hash_hex" line per account
 * (hash = PBKDF2-HMAC-SHA256, Library/Crypto). It lives on the boot disk
 * beside the folders it describes, so the accounts survive a reboot:
 *
 *     /home/.users.db          the accounts
 *     /home/<name>/            each account's folder (Session.h)
 *
 * When the disk cannot be written the store falls back to the tmpfs
 * /var/System/users.db, which -- as every store did before -- lasts one
 * boot. An account's uid is 1000 + its line number, so lines are only ever
 * appended.
 */

#define ACCOUNTS_DB_FILE          "/home/.users.db"
#define ACCOUNTS_DB_FILE_VOLATILE "/var/System/users.db"

#define ACCOUNTS_MAX       32u
#define ACCOUNT_NAME_MAX   32u          /* characters, like useradd's */
#define ACCOUNT_UID_FIRST  1000u

typedef struct {
    char     name[ACCOUNT_NAME_MAX + 1u];
    uint32_t uid;
} account_t;

/* Read the store into `out`; returns how many accounts there are. */
uint32_t accounts_load(account_t *out, uint32_t cap);

/* Why `name` cannot be a new account (a sentence for the dialog), or NULL
 * when it can: 1-32 of [a-z0-9_-] starting with a letter or '_', not a
 * system account's, not taken (FAT32 compares names without case, and so
 * does this). */
const char *accounts_check_name(const char *name,
                                const account_t *list, uint32_t count);

/* Whether `password` is `name`'s. */
bool accounts_verify(const char *name, const char *password);

/* Add `name` with `password` to the store. false when it cannot be saved. */
bool accounts_create(const char *name, const char *password);

/* Set the system up for `account` and record the session: make its folder
 * (and the standard ones inside it), write /etc/passwd and /etc/group with
 * every account in `list`, and write /run/session.{user,uid,home}. The home
 * is /home/<name>, or /tmp when that cannot be made. */
void accounts_begin_session(const account_t *account,
                            const account_t *list, uint32_t count);
