#include "Nfs.h"

#include <string.h>

#include "Process.h"

#define PORT_MAPPER     111u
#define PORT_NFS        2049u
#define PROGRAM_MAPPER  100000u
#define PROGRAM_NFS     100003u
#define PROGRAM_MOUNT   100005u
#define MAPPER_VERSION  2u
#define PROTOCOL_TCP    6u
#define VERSION_3       3u

#define MAPPER_GET_PORT 3u
#define MOUNT_ADD       1u

#define DO_GET_ATTR     1u
#define DO_SET_ATTR     2u
#define DO_LOOKUP       3u
#define DO_ACCESS       4u
#define DO_READ_LINK    5u
#define DO_READ         6u
#define DO_WRITE        7u
#define DO_CREATE       8u
#define DO_MAKE_FOLDER  9u
#define DO_MAKE_LINK    10u
#define DO_REMOVE       12u
#define DO_REMOVE_DIR   13u
#define DO_RENAME       14u
#define DO_LINK         15u
#define DO_READ_DIR     17u
#define DO_SPACE        18u
#define DO_INFO         19u
#define DO_COMMIT       21u

#define CREATE_NEW      1u
#define WRITE_UNSTABLE  0u
#define WRITE_DURABLE   2u
#define TIME_GIVEN      2u

#define STATUS_LATER    10008u
#define LATER_TRIES     20u
#define LATER_PAUSE_MS  500u
#define PROBE_MS        4000u
#define PATIENCE_MS     60000u
#define TRANSFER_MAX    (128u * 1024u)
#define TRANSFER_MIN    4096u
#define LIST_NAMES      8192u
#define LIST_BYTES      32768u

#define ERROR_IO     (-5)

static int32_t errno_of(uint32_t status)
{
    static const struct {
        uint16_t status;
        int16_t  error;
    } others[] = {
        {63u, -36}, {66u, -39}, {69u, -122}, {70u, -116}, {71u, -5}, {10001u, -116},
        {10002u, -11}, {10003u, -22}, {10004u, -95}, {10005u, -22}, {10006u, -5}, {10007u, -22},
    };
    if (status < 35u) return -(int32_t)status;
    for (uint32_t i = 0u; i < sizeof(others) / sizeof(others[0]); ++i) {
        if (others[i].status == status) return others[i].error;
    }
    return ERROR_IO;
}

static uint32_t text_size(const char *text)
{
    return (uint32_t)strlen(text);
}

static void put_text(xdr_t *x, const char *text)
{
    xdr_put_bytes(x, text, text_size(text));
}

static void put_handle(xdr_t *x, const nfs_handle_t *handle)
{
    xdr_put_bytes(x, handle->data, handle->size);
}

static void put_place(xdr_t *x, const nfs_handle_t *folder, const char *name)
{
    put_handle(x, folder);
    put_text(x, name);
}

static void put_change(xdr_t *x, const nfs_change_t *change)
{
    const uint32_t valid = change->valid;
    xdr_put(x, (valid & NFS_SET_MODE) != 0u);
    if ((valid & NFS_SET_MODE) != 0u) xdr_put(x, change->mode);
    xdr_put(x, (valid & NFS_SET_UID) != 0u);
    if ((valid & NFS_SET_UID) != 0u) xdr_put(x, change->uid);
    xdr_put(x, (valid & NFS_SET_GID) != 0u);
    if ((valid & NFS_SET_GID) != 0u) xdr_put(x, change->gid);
    xdr_put(x, (valid & NFS_SET_SIZE) != 0u);
    if ((valid & NFS_SET_SIZE) != 0u) xdr_put_long(x, change->size);
    xdr_put(x, (valid & NFS_SET_ATIME) != 0u ? TIME_GIVEN : 0u);
    if ((valid & NFS_SET_ATIME) != 0u) {
        xdr_put(x, change->atime.seconds);
        xdr_put(x, change->atime.nanoseconds);
    }
    xdr_put(x, (valid & NFS_SET_MTIME) != 0u ? TIME_GIVEN : 0u);
    if ((valid & NFS_SET_MTIME) != 0u) {
        xdr_put(x, change->mtime.seconds);
        xdr_put(x, change->mtime.nanoseconds);
    }
}

static nfs_time_t get_time(xdr_t *x)
{
    nfs_time_t time;
    time.seconds = xdr_get(x);
    time.nanoseconds = xdr_get(x);
    return time;
}

static void get_attr(xdr_t *x, nfs_attr_t *attr)
{
    attr->type = xdr_get(x);
    attr->mode = xdr_get(x) & 07777u;
    attr->links = xdr_get(x);
    attr->uid = xdr_get(x);
    attr->gid = xdr_get(x);
    attr->size = xdr_get_long(x);
    attr->used = xdr_get_long(x);
    (void)xdr_get_long(x);
    (void)xdr_get_long(x);
    attr->id = xdr_get_long(x);
    attr->atime = get_time(x);
    attr->mtime = get_time(x);
    attr->ctime = get_time(x);
    attr->known = !x->bad;
}

static void get_maybe_attr(xdr_t *x, nfs_attr_t *attr)
{
    nfs_attr_t ignored;
    if (attr == NULL) attr = &ignored;
    attr->known = false;
    if (xdr_get(x) != 0u) get_attr(x, attr);
}

static void get_changes(xdr_t *x)
{
    if (xdr_get(x) != 0u) {
        (void)xdr_get_long(x);
        (void)get_time(x);
        (void)get_time(x);
    }
    get_maybe_attr(x, NULL);
}

static void get_handle(xdr_t *x, nfs_handle_t *handle)
{
    const uint8_t *data = xdr_get_bytes(x, NFS_HANDLE_MAX, &handle->size);
    if (data != NULL) memcpy(handle->data, data, handle->size);
}

static int32_t finish(nfs_t *nfs)
{
    xdr_t *x = &nfs->rpc.reply;
    for (uint32_t tries = 0u;; ++tries) {
        const int32_t rc = rpc_finish(&nfs->rpc);
        if (rc != RPC_ANSWERED) return rc;
        const uint32_t status = xdr_get(x);
        if (x->bad) return ERROR_IO;
        if (status != STATUS_LATER) return errno_of(status);
        if (tries >= LATER_TRIES) return ERROR_IO;
        sleep_ms(LATER_PAUSE_MS);
    }
}

static int32_t whole(const nfs_t *nfs)
{
    return nfs->rpc.reply.bad ? ERROR_IO : 0;
}

static uint16_t ask_port(nfs_t *nfs, uint32_t program)
{
    rpc_aim(&nfs->rpc, PORT_MAPPER, PROGRAM_MAPPER, MAPPER_VERSION);
    xdr_t *x = rpc_begin(&nfs->rpc, MAPPER_GET_PORT);
    xdr_put(x, program);
    xdr_put(x, VERSION_3);
    xdr_put(x, PROTOCOL_TCP);
    xdr_put(x, 0u);
    if (rpc_finish(&nfs->rpc) != RPC_ANSWERED) return 0u;
    const uint32_t port = xdr_get(&nfs->rpc.reply);
    return nfs->rpc.reply.bad || port > 65535u ? 0u : (uint16_t)port;
}

static int32_t get_root(nfs_t *nfs, uint16_t port, const char *path)
{
    rpc_aim(&nfs->rpc, port, PROGRAM_MOUNT, VERSION_3);
    put_text(rpc_begin(&nfs->rpc, MOUNT_ADD), path);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_handle(&nfs->rpc.reply, &nfs->root);
    return whole(nfs);
}

static uint32_t limit(uint32_t given)
{
    return given < TRANSFER_MIN ? TRANSFER_MIN : given > TRANSFER_MAX ? TRANSFER_MAX : given;
}

static int32_t learn_limits(nfs_t *nfs)
{
    xdr_t *x = &nfs->rpc.reply;
    put_handle(rpc_begin(&nfs->rpc, DO_INFO), &nfs->root);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_maybe_attr(x, NULL);
    nfs->read_max = limit(xdr_get(x));
    xdr_skip(x, 8u);
    nfs->write_max = limit(xdr_get(x));
    return whole(nfs);
}

int32_t nfs_connect(nfs_t *nfs, uint32_t address, uint16_t port, const char *path)
{
    nfs->rpc.address = address;
    nfs->rpc.patience_ms = 0u;
    uint16_t mount_port = ask_port(nfs, PROGRAM_MOUNT);
    uint16_t nfs_port = port;
    if (mount_port != 0u && port == 0u) nfs_port = ask_port(nfs, PROGRAM_NFS);
    if (nfs_port == 0u) nfs_port = PORT_NFS;
    if (mount_port == 0u) mount_port = nfs_port;
    nfs->rpc.patience_ms = PROBE_MS;
    int32_t rc = get_root(nfs, mount_port, path);
    if (rc != 0) return rc;
    rpc_aim(&nfs->rpc, nfs_port, PROGRAM_NFS, VERSION_3);
    rc = learn_limits(nfs);
    nfs->rpc.patience_ms = PATIENCE_MS;
    return rc;
}

int32_t nfs_get_attr(nfs_t *nfs, const nfs_handle_t *file, nfs_attr_t *attr)
{
    put_handle(rpc_begin(&nfs->rpc, DO_GET_ATTR), file);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_attr(&nfs->rpc.reply, attr);
    return whole(nfs);
}

int32_t nfs_set_attr(nfs_t *nfs, const nfs_handle_t *file, const nfs_change_t *change)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_SET_ATTR);
    put_handle(x, file);
    put_change(x, change);
    xdr_put(x, 0u);
    return finish(nfs);
}

static int32_t fill_attr(nfs_t *nfs, const nfs_handle_t *file, nfs_attr_t *attr)
{
    const int32_t rc = whole(nfs);
    return rc != 0 || attr->known ? rc : nfs_get_attr(nfs, file, attr);
}

int32_t nfs_lookup(nfs_t *nfs, const nfs_handle_t *folder, const char *name, nfs_handle_t *file,
                   nfs_attr_t *attr)
{
    put_place(rpc_begin(&nfs->rpc, DO_LOOKUP), folder, name);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_handle(&nfs->rpc.reply, file);
    get_maybe_attr(&nfs->rpc.reply, attr);
    return fill_attr(nfs, file, attr);
}

int32_t nfs_access(nfs_t *nfs, const nfs_handle_t *file, uint32_t wanted, uint32_t *given)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_ACCESS);
    put_handle(x, file);
    xdr_put(x, wanted);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_maybe_attr(&nfs->rpc.reply, NULL);
    *given = xdr_get(&nfs->rpc.reply);
    return whole(nfs);
}

int32_t nfs_read_link(nfs_t *nfs, const nfs_handle_t *file, const uint8_t **text, uint32_t *size)
{
    put_handle(rpc_begin(&nfs->rpc, DO_READ_LINK), file);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_maybe_attr(&nfs->rpc.reply, NULL);
    *text = xdr_get_bytes(&nfs->rpc.reply, NFS_PATH_MAX, size);
    return whole(nfs);
}

int32_t nfs_read(nfs_t *nfs, const nfs_handle_t *file, uint64_t offset, uint32_t size,
                 const uint8_t **data, uint32_t *got, bool *end)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_READ);
    put_handle(x, file);
    xdr_put_long(x, offset);
    xdr_put(x, size < nfs->read_max ? size : nfs->read_max);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    x = &nfs->rpc.reply;
    get_maybe_attr(x, NULL);
    (void)xdr_get(x);
    *end = xdr_get(x) != 0u;
    *data = xdr_get_bytes(x, size, got);
    return whole(nfs);
}

int32_t nfs_write(nfs_t *nfs, const nfs_handle_t *file, uint64_t offset, const void *data,
                  uint32_t size, bool durable, uint32_t *wrote, uint64_t *verifier)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_WRITE);
    if (size > nfs->write_max) size = nfs->write_max;
    put_handle(x, file);
    xdr_put_long(x, offset);
    xdr_put(x, size);
    xdr_put(x, durable ? WRITE_DURABLE : WRITE_UNSTABLE);
    xdr_put_bytes(x, data, size);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    x = &nfs->rpc.reply;
    get_changes(x);
    *wrote = xdr_get(x);
    (void)xdr_get(x);
    *verifier = xdr_get_long(x);
    return *wrote == 0u || *wrote > size ? ERROR_IO : whole(nfs);
}

int32_t nfs_commit(nfs_t *nfs, const nfs_handle_t *file, uint64_t *verifier)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_COMMIT);
    put_handle(x, file);
    xdr_put_long(x, 0u);
    xdr_put(x, 0u);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_changes(&nfs->rpc.reply);
    *verifier = xdr_get_long(&nfs->rpc.reply);
    return whole(nfs);
}

static int32_t finish_new(nfs_t *nfs, const nfs_handle_t *folder, const char *name,
                          nfs_handle_t *file, nfs_attr_t *attr)
{
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    xdr_t *x = &nfs->rpc.reply;
    if (xdr_get(x) == 0u) return nfs_lookup(nfs, folder, name, file, attr);
    get_handle(x, file);
    get_maybe_attr(x, attr);
    return fill_attr(nfs, file, attr);
}

int32_t nfs_create(nfs_t *nfs, const nfs_handle_t *folder, const char *name, uint32_t mode,
                   nfs_handle_t *file, nfs_attr_t *attr)
{
    const nfs_change_t change = {.valid = NFS_SET_MODE, .mode = mode & 07777u};
    xdr_t *x = rpc_begin(&nfs->rpc, DO_CREATE);
    put_place(x, folder, name);
    xdr_put(x, CREATE_NEW);
    put_change(x, &change);
    return finish_new(nfs, folder, name, file, attr);
}

int32_t nfs_make_folder(nfs_t *nfs, const nfs_handle_t *folder, const char *name, uint32_t mode,
                        nfs_handle_t *file, nfs_attr_t *attr)
{
    const nfs_change_t change = {.valid = NFS_SET_MODE, .mode = mode & 07777u};
    xdr_t *x = rpc_begin(&nfs->rpc, DO_MAKE_FOLDER);
    put_place(x, folder, name);
    put_change(x, &change);
    return finish_new(nfs, folder, name, file, attr);
}

int32_t nfs_make_link(nfs_t *nfs, const nfs_handle_t *folder, const char *name,
                      const char *target, nfs_handle_t *file, nfs_attr_t *attr)
{
    const nfs_change_t change = {.valid = NFS_SET_MODE, .mode = 0777u};
    xdr_t *x = rpc_begin(&nfs->rpc, DO_MAKE_LINK);
    put_place(x, folder, name);
    put_change(x, &change);
    put_text(x, target);
    return finish_new(nfs, folder, name, file, attr);
}

int32_t nfs_remove(nfs_t *nfs, const nfs_handle_t *folder, const char *name, bool is_folder)
{
    put_place(rpc_begin(&nfs->rpc, is_folder ? DO_REMOVE_DIR : DO_REMOVE), folder, name);
    return finish(nfs);
}

int32_t nfs_rename(nfs_t *nfs, const nfs_handle_t *from, const char *old_name,
                   const nfs_handle_t *to, const char *new_name)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_RENAME);
    put_place(x, from, old_name);
    put_place(x, to, new_name);
    return finish(nfs);
}

int32_t nfs_link(nfs_t *nfs, const nfs_handle_t *file, const nfs_handle_t *folder,
                 const char *name)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_LINK);
    put_handle(x, file);
    put_place(x, folder, name);
    return finish(nfs);
}

int32_t nfs_space(nfs_t *nfs, nfs_space_t *space)
{
    put_handle(rpc_begin(&nfs->rpc, DO_SPACE), &nfs->root);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    xdr_t *x = &nfs->rpc.reply;
    get_maybe_attr(x, NULL);
    space->total = xdr_get_long(x);
    space->free = xdr_get_long(x);
    space->available = xdr_get_long(x);
    space->files = xdr_get_long(x);
    space->files_free = xdr_get_long(x);
    return whole(nfs);
}

int32_t nfs_list(nfs_t *nfs, const nfs_handle_t *folder, uint64_t cookie, uint64_t *verifier)
{
    xdr_t *x = rpc_begin(&nfs->rpc, DO_READ_DIR);
    put_handle(x, folder);
    xdr_put_long(x, cookie);
    xdr_put_long(x, cookie != 0u ? *verifier : 0u);
    xdr_put(x, LIST_NAMES);
    xdr_put(x, LIST_BYTES);
    const int32_t rc = finish(nfs);
    if (rc != 0) return rc;
    get_maybe_attr(&nfs->rpc.reply, NULL);
    *verifier = xdr_get_long(&nfs->rpc.reply);
    return whole(nfs);
}

static bool is_name(const uint8_t *text, uint32_t size)
{
    if (text == NULL || size == 0u || (size == 1u && text[0] == '.') ||
        (size == 2u && text[0] == '.' && text[1] == '.')) {
        return false;
    }
    return memchr(text, '/', size) == NULL && memchr(text, '\0', size) == NULL;
}

bool nfs_next_entry(nfs_t *nfs, nfs_entry_t *entry, bool *end)
{
    xdr_t *x = &nfs->rpc.reply;
    while (xdr_get(x) != 0u) {
        uint32_t size;
        entry->id = xdr_get_long(x);
        const uint8_t *name = xdr_get_bytes(x, NFS_NAME_MAX, &size);
        entry->cookie = xdr_get_long(x);
        get_maybe_attr(x, &entry->attr);
        entry->has_handle = xdr_get(x) != 0u;
        if (entry->has_handle) get_handle(x, &entry->handle);
        if (x->bad) break;
        if (is_name(name, size)) {
            memcpy(entry->name, name, size);
            entry->name[size] = '\0';
            return true;
        }
    }
    *end = !x->bad && xdr_get(x) != 0u;
    return false;
}
