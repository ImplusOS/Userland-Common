#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "Rpc.h"

#define NFS_HANDLE_MAX 64u
#define NFS_NAME_MAX   255u
#define NFS_PATH_MAX   1024u

#define NFS_TYPE_FILE      1u
#define NFS_TYPE_DIRECTORY 2u
#define NFS_TYPE_LINK      5u

#define NFS_MAY_READ    0x01u
#define NFS_MAY_CHANGE  0x04u
#define NFS_MAY_EXTEND  0x08u

#define NFS_SET_MODE  (1u << 0)
#define NFS_SET_UID   (1u << 1)
#define NFS_SET_GID   (1u << 2)
#define NFS_SET_SIZE  (1u << 3)
#define NFS_SET_ATIME (1u << 4)
#define NFS_SET_MTIME (1u << 5)

typedef struct {
    uint32_t size;
    uint8_t  data[NFS_HANDLE_MAX];
} nfs_handle_t;

typedef struct {
    uint32_t seconds;
    uint32_t nanoseconds;
} nfs_time_t;

typedef struct {
    bool       known;
    uint32_t   type;
    uint32_t   mode;
    uint32_t   links;
    uint32_t   uid;
    uint32_t   gid;
    uint64_t   size;
    uint64_t   used;
    uint64_t   id;
    nfs_time_t atime;
    nfs_time_t mtime;
    nfs_time_t ctime;
} nfs_attr_t;

typedef struct {
    uint32_t   valid;
    uint32_t   mode;
    uint32_t   uid;
    uint32_t   gid;
    uint64_t   size;
    nfs_time_t atime;
    nfs_time_t mtime;
} nfs_change_t;

typedef struct {
    uint64_t total;
    uint64_t free;
    uint64_t available;
    uint64_t files;
    uint64_t files_free;
} nfs_space_t;

typedef struct {
    uint64_t     id;
    uint64_t     cookie;
    char         name[NFS_NAME_MAX + 1u];
    bool         has_handle;
    nfs_handle_t handle;
    nfs_attr_t   attr;
} nfs_entry_t;

typedef struct {
    rpc_t        rpc;
    nfs_handle_t root;
    uint32_t     read_max;
    uint32_t     write_max;
} nfs_t;

int32_t nfs_connect(nfs_t *nfs, uint32_t address, uint16_t port, const char *path);
int32_t nfs_get_attr(nfs_t *nfs, const nfs_handle_t *file, nfs_attr_t *attr);
int32_t nfs_set_attr(nfs_t *nfs, const nfs_handle_t *file, const nfs_change_t *change);
int32_t nfs_lookup(nfs_t *nfs, const nfs_handle_t *folder, const char *name, nfs_handle_t *file,
                   nfs_attr_t *attr);
int32_t nfs_access(nfs_t *nfs, const nfs_handle_t *file, uint32_t wanted, uint32_t *given);
int32_t nfs_read_link(nfs_t *nfs, const nfs_handle_t *file, const uint8_t **text, uint32_t *size);
int32_t nfs_read(nfs_t *nfs, const nfs_handle_t *file, uint64_t offset, uint32_t size,
                 const uint8_t **data, uint32_t *got, bool *end);
int32_t nfs_write(nfs_t *nfs, const nfs_handle_t *file, uint64_t offset, const void *data,
                  uint32_t size, bool durable, uint32_t *wrote, uint64_t *verifier);
int32_t nfs_commit(nfs_t *nfs, const nfs_handle_t *file, uint64_t *verifier);
int32_t nfs_create(nfs_t *nfs, const nfs_handle_t *folder, const char *name, uint32_t mode,
                   nfs_handle_t *file, nfs_attr_t *attr);
int32_t nfs_make_folder(nfs_t *nfs, const nfs_handle_t *folder, const char *name, uint32_t mode,
                        nfs_handle_t *file, nfs_attr_t *attr);
int32_t nfs_make_link(nfs_t *nfs, const nfs_handle_t *folder, const char *name,
                      const char *target, nfs_handle_t *file, nfs_attr_t *attr);
int32_t nfs_remove(nfs_t *nfs, const nfs_handle_t *folder, const char *name, bool is_folder);
int32_t nfs_rename(nfs_t *nfs, const nfs_handle_t *from, const char *old_name,
                   const nfs_handle_t *to, const char *new_name);
int32_t nfs_link(nfs_t *nfs, const nfs_handle_t *file, const nfs_handle_t *folder,
                 const char *name);
int32_t nfs_space(nfs_t *nfs, nfs_space_t *space);
int32_t nfs_list(nfs_t *nfs, const nfs_handle_t *folder, uint64_t cookie, uint64_t *verifier);
bool nfs_next_entry(nfs_t *nfs, nfs_entry_t *entry, bool *end);
