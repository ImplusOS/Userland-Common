#include "Serve.h"

#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "FuseProtocol.h"
#include "Nodes.h"
#include "Process.h"

#define MESSAGE_MAX    (1024u * 1024u)
#define WRITE_MAX      (60u * 1024u)
#define PENDING_BYTES  (4u * 1024u * 1024u)
#define PENDING_MAX    1024u
#define FOLDERS_MAX    64u
#define VALID_SECONDS  3u
#define BLOCK          4096u
#define SECTOR         512u
#define OPEN_MODES     3u
#define TYPE_SHIFT     12u

#define ERROR_IO            (-5)
#define ERROR_NO_MEMORY     (-12)
#define ERROR_ACCESS        (-13)
#define ERROR_INVALID       (-22)
#define ERROR_TOO_MANY      (-24)
#define ERROR_NOT_SUPPORTED (-38)
#define ERROR_STALE         (-116)

typedef struct {
    uint64_t node;
    uint64_t offset;
    uint32_t size;
    uint32_t at;
} pending_t;

typedef struct {
    bool     used;
    uint64_t verifier;
} folder_t;

typedef struct {
    const fuse_in_header_t *header;
    const uint8_t          *body;
    uint32_t                size;
    node_t                 *node;
} request_t;

static nfs_t    *g_nfs;
static uint32_t  g_uid, g_gid;
static uint8_t  *g_in, *g_out;
static uint32_t  g_out_size;
static uint8_t  *g_held;
static uint32_t  g_held_size;
static pending_t g_pending[PENDING_MAX];
static uint32_t  g_pending_count;
static uint64_t  g_verifier;
static folder_t  g_folders[FOLDERS_MAX];
static uint32_t  g_open_files;
static uint32_t  g_hidden_count;

static void *answer(uint32_t size)
{
    void *at = g_out + sizeof(fuse_out_header_t);
    memset(at, 0, size);
    g_out_size = size;
    return at;
}

static uint32_t shown_type(uint32_t type)
{
    static const uint8_t types[] = {0u, 8u, 4u, 6u, 2u, 10u, 12u, 1u};
    return type < sizeof(types) ? types[type] : 0u;
}

static void show_attr(const nfs_attr_t *from, fuse_attr_t *to)
{
    *to = (fuse_attr_t){
        .ino = from->id, .size = from->size, .blocks = (from->used + SECTOR - 1u) / SECTOR,
        .atime = from->atime.seconds, .mtime = from->mtime.seconds, .ctime = from->ctime.seconds,
        .atimensec = from->atime.nanoseconds, .mtimensec = from->mtime.nanoseconds,
        .ctimensec = from->ctime.nanoseconds,
        .mode = (shown_type(from->type) << TYPE_SHIFT) | from->mode, .nlink = from->links,
        .uid = from->uid == g_nfs->rpc.uid ? g_uid : from->uid,
        .gid = from->gid == g_nfs->rpc.gid ? g_gid : from->gid, .blksize = BLOCK,
    };
}

static int32_t show_entry(const nfs_handle_t *handle, const nfs_attr_t *attr)
{
    const node_t *node = node_learn(handle);
    if (node == NULL) return ERROR_NO_MEMORY;
    fuse_entry_out_t *out = answer(sizeof(*out));
    out->nodeid = node->id;
    out->entry_valid = VALID_SECONDS;
    out->attr_valid = VALID_SECONDS;
    show_attr(attr, &out->attr);
    return 0;
}

static int32_t show_current(node_t *node)
{
    nfs_attr_t attr;
    const int32_t rc = nfs_get_attr(g_nfs, &node->handle, &attr);
    if (rc != 0) return rc;
    fuse_attr_out_t *out = answer(sizeof(*out));
    out->attr_valid = VALID_SECONDS;
    show_attr(&attr, &out->attr);
    return 0;
}

static const char *text_at(const request_t *r, uint32_t at)
{
    return at < r->size && memchr(r->body + at, '\0', r->size - at) != NULL
               ? (const char *)r->body + at : NULL;
}

static int32_t write_again(void)
{
    int32_t result = 0;
    for (uint32_t i = 0u; i < g_pending_count; ++i) {
        const pending_t *p = &g_pending[i];
        const node_t *node = node_at(p->node);
        uint32_t done = 0u, wrote = 0u;
        while (node != NULL && done < p->size) {
            const int32_t rc = nfs_write(g_nfs, &node->handle, p->offset + done,
                                         g_held + p->at + done, p->size - done, true, &wrote,
                                         &g_verifier);
            if (rc != 0) {
                result = rc;
                break;
            }
            done += wrote;
        }
    }
    return result;
}

static int32_t make_durable(void)
{
    int32_t result = 0;
    bool lost = false;
    for (uint32_t i = 0u; i < g_pending_count && !lost; ++i) {
        bool asked = false;
        for (uint32_t k = 0u; k < i && !asked; ++k) asked = g_pending[k].node == g_pending[i].node;
        const node_t *node = asked ? NULL : node_at(g_pending[i].node);
        uint64_t verifier = g_verifier;
        const int32_t rc = node != NULL ? nfs_commit(g_nfs, &node->handle, &verifier) : 0;
        result = rc != 0 ? rc : result;
        lost = verifier != g_verifier;
    }
    if (lost) result = write_again();
    g_pending_count = 0u;
    g_held_size = 0u;
    return result;
}

static bool is_pending(uint64_t id)
{
    for (uint32_t i = 0u; i < g_pending_count; ++i) {
        if (g_pending[i].node == id) return true;
    }
    return false;
}

static int32_t hold(uint64_t id, uint64_t offset, const uint8_t *data, uint32_t size)
{
    pending_t *last = g_pending_count != 0u ? &g_pending[g_pending_count - 1u] : NULL;
    memcpy(g_held + g_held_size, data, size);
    if (last != NULL && last->node == id && last->offset + last->size == offset) {
        last->size += size;
    } else {
        g_pending[g_pending_count++] = (pending_t){id, offset, size, g_held_size};
    }
    g_held_size += size;
    return g_pending_count == PENDING_MAX || g_held_size + WRITE_MAX > PENDING_BYTES
               ? make_durable() : 0;
}

static int32_t do_lookup(const request_t *r)
{
    const char *name = text_at(r, 0u);
    nfs_handle_t handle;
    nfs_attr_t attr;
    if (name == NULL) return ERROR_INVALID;
    if (!recent_find(r->header->nodeid, name, &handle, &attr)) {
        const int32_t rc = nfs_lookup(g_nfs, &r->node->handle, name, &handle, &attr);
        if (rc != 0) return rc;
    }
    return show_entry(&handle, &attr);
}

static nfs_time_t time_of(uint64_t seconds, uint32_t nanoseconds)
{
    return (nfs_time_t){(uint32_t)seconds, nanoseconds};
}

static int32_t do_set_attr(const request_t *r)
{
    fuse_setattr_in_t in;
    if (r->size < sizeof(in)) return ERROR_INVALID;
    memcpy(&in, r->body, sizeof(in));
    nfs_change_t change = {
        .mode = in.mode & 07777u, .uid = in.uid == g_uid ? g_nfs->rpc.uid : in.uid,
        .gid = in.gid == g_gid ? g_nfs->rpc.gid : in.gid, .size = in.size,
        .atime = time_of(in.atime, in.atimensec), .mtime = time_of(in.mtime, in.mtimensec),
    };
    static const struct {
        uint32_t from, to;
    } kinds[] = {
        {FUSE_SET_MODE, NFS_SET_MODE}, {FUSE_SET_UID, NFS_SET_UID}, {FUSE_SET_GID, NFS_SET_GID},
        {FUSE_SET_SIZE, NFS_SET_SIZE}, {FUSE_SET_ATIME, NFS_SET_ATIME},
        {FUSE_SET_MTIME, NFS_SET_MTIME},
    };
    for (uint32_t i = 0u; i < sizeof(kinds) / sizeof(kinds[0]); ++i) {
        if ((in.valid & kinds[i].from) != 0u) change.valid |= kinds[i].to;
    }
    if (is_pending(r->header->nodeid)) {
        const int32_t rc = make_durable();
        if (rc != 0) return rc;
    }
    const int32_t rc = nfs_set_attr(g_nfs, &r->node->handle, &change);
    recent_clear();
    return rc != 0 ? rc : show_current(r->node);
}

static int32_t do_read_link(const request_t *r)
{
    const uint8_t *text;
    uint32_t size;
    const int32_t rc = nfs_read_link(g_nfs, &r->node->handle, &text, &size);
    if (rc != 0) return rc;
    memcpy(answer(size), text, size);
    return 0;
}

static int32_t do_create(const request_t *r, uint32_t opcode)
{
    uint32_t words[4] = {0u};
    const uint32_t fixed = opcode == FUSE_MKDIR ? 8u : opcode == FUSE_MKNOD ? 16u : 0u;
    if (r->size < fixed) return ERROR_INVALID;
    memcpy(words, r->body, fixed);
    const char *name = text_at(r, fixed);
    if (name == NULL) return ERROR_INVALID;
    nfs_handle_t handle;
    nfs_attr_t attr;
    int32_t rc;
    if (opcode == FUSE_MKDIR) {
        rc = nfs_make_folder(g_nfs, &r->node->handle, name, words[0] & ~words[1], &handle, &attr);
    } else if (opcode == FUSE_MKNOD) {
        rc = nfs_create(g_nfs, &r->node->handle, name, words[0] & ~words[2], &handle, &attr);
    } else {
        const char *target = text_at(r, (uint32_t)strlen(name) + 1u);
        if (target == NULL) return ERROR_INVALID;
        rc = nfs_make_link(g_nfs, &r->node->handle, name, target, &handle, &attr);
    }
    recent_clear();
    return rc != 0 ? rc : show_entry(&handle, &attr);
}

static void name_hidden(char *out, uint64_t id)
{
    static const char digits[] = "0123456789abcdef";
    const uint64_t mark = (get_uptime_ms() << 20) ^ (id << 4) ^ ++g_hidden_count;
    memcpy(out, ".nfs", 4u);
    for (uint32_t i = 0u; i < 16u; ++i) out[4u + i] = digits[(mark >> (60u - 4u * i)) & 15u];
    out[20] = '\0';
}

static node_t *open_victim(const nfs_handle_t *folder, const char *name)
{
    nfs_handle_t handle;
    nfs_attr_t attr;
    if (g_open_files == 0u || nfs_lookup(g_nfs, folder, name, &handle, &attr) != 0) return NULL;
    node_t *node = node_known(&handle);
    return node != NULL && node->open != 0u && !node->hidden && attr.links <= 1u ? node : NULL;
}

static int32_t hide(node_t *node, const nfs_handle_t *folder, const char *name)
{
    char hidden[sizeof(node->hidden_name)];
    name_hidden(hidden, node->id);
    const int32_t rc = nfs_rename(g_nfs, folder, name, folder, hidden);
    if (rc == 0) {
        node->hidden = true;
        node->hidden_in = *folder;
        memcpy(node->hidden_name, hidden, sizeof(hidden));
    }
    return rc;
}

static int32_t do_remove(const request_t *r, bool is_folder)
{
    const char *name = text_at(r, 0u);
    if (name == NULL) return ERROR_INVALID;
    recent_clear();
    node_t *open = is_folder ? NULL : open_victim(&r->node->handle, name);
    return open != NULL ? hide(open, &r->node->handle, name)
                        : nfs_remove(g_nfs, &r->node->handle, name, is_folder);
}

static int32_t do_rename(const request_t *r)
{
    uint64_t to_id;
    if (r->size < sizeof(to_id)) return ERROR_INVALID;
    memcpy(&to_id, r->body, sizeof(to_id));
    const node_t *to = node_at(to_id);
    const char *from_name = text_at(r, sizeof(to_id));
    const char *to_name = from_name != NULL
        ? text_at(r, (uint32_t)(sizeof(to_id) + strlen(from_name) + 1u)) : NULL;
    if (to == NULL || to_name == NULL) return ERROR_INVALID;
    recent_clear();
    node_t *open = open_victim(&to->handle, to_name);
    if (open != NULL) {
        const int32_t rc = hide(open, &to->handle, to_name);
        if (rc != 0) return rc;
    }
    return nfs_rename(g_nfs, &r->node->handle, from_name, &to->handle, to_name);
}

static int32_t do_link(const request_t *r)
{
    uint64_t id;
    if (r->size < sizeof(id)) return ERROR_INVALID;
    memcpy(&id, r->body, sizeof(id));
    const node_t *file = node_at(id);
    const char *name = text_at(r, sizeof(id));
    nfs_attr_t attr;
    if (file == NULL || name == NULL) return ERROR_INVALID;
    recent_clear();
    int32_t rc = nfs_link(g_nfs, &file->handle, &r->node->handle, name);
    if (rc == 0) rc = nfs_get_attr(g_nfs, &file->handle, &attr);
    return rc != 0 ? rc : show_entry(&file->handle, &attr);
}

static int32_t may_open(const node_t *node, uint32_t mode, const nfs_attr_t *attr)
{
    const uint32_t wanted = (mode != 1u ? NFS_MAY_READ : 0u) |
                            (mode != 0u ? NFS_MAY_CHANGE | NFS_MAY_EXTEND : 0u);
    uint32_t given = 0u;
    const int32_t rc = nfs_access(g_nfs, &node->handle, wanted, &given);
    if (rc != 0) return rc;
    return (given & wanted) == wanted || attr->uid == g_nfs->rpc.uid ? 0 : ERROR_ACCESS;
}

static int32_t do_open(const request_t *r)
{
    fuse_open_in_t in;
    nfs_attr_t attr;
    node_t *node = r->node;
    if (r->size < sizeof(in)) return ERROR_INVALID;
    memcpy(&in, r->body, sizeof(in));
    int32_t rc = nfs_get_attr(g_nfs, &node->handle, &attr);
    if (rc == 0) rc = may_open(node, in.flags & OPEN_MODES, &attr);
    if (rc != 0) return rc;
    fuse_open_out_t *out = answer(sizeof(*out));
    if (node->seen_size == attr.size && node->seen_mtime.seconds == attr.mtime.seconds &&
        node->seen_mtime.nanoseconds == attr.mtime.nanoseconds && attr.mtime.seconds != 0u) {
        out->open_flags = FUSE_KEEP_CACHE;
    }
    node->seen_size = attr.size;
    node->seen_mtime = attr.mtime;
    ++node->open;
    ++g_open_files;
    return 0;
}

static int32_t do_read(const request_t *r)
{
    fuse_read_in_t in;
    if (r->size < sizeof(in)) return ERROR_INVALID;
    memcpy(&in, r->body, sizeof(in));
    if (in.size > MESSAGE_MAX - sizeof(fuse_out_header_t)) return ERROR_INVALID;
    uint8_t *to = g_out + sizeof(fuse_out_header_t);
    uint32_t done = 0u;
    bool end = false;
    while (done < in.size && !end) {
        const uint8_t *data;
        uint32_t got = 0u;
        const int32_t rc = nfs_read(g_nfs, &r->node->handle, in.offset + done, in.size - done,
                                    &data, &got, &end);
        if (rc != 0) return rc;
        memcpy(to + done, data, got);
        done += got;
        end = end || got == 0u;
    }
    g_out_size = done;
    return 0;
}

static int32_t do_write(const request_t *r)
{
    fuse_write_in_t in;
    if (r->size < sizeof(in)) return ERROR_INVALID;
    memcpy(&in, r->body, sizeof(in));
    const uint8_t *data = r->body + sizeof(in);
    recent_clear();
    if (in.size > WRITE_MAX || in.size > r->size - sizeof(in)) return ERROR_INVALID;
    uint32_t done = 0u;
    while (done < in.size) {
        uint32_t wrote = 0u;
        uint64_t verifier = 0u;
        int32_t rc = nfs_write(g_nfs, &r->node->handle, in.offset + done, data + done,
                               in.size - done, false, &wrote, &verifier);
        if (rc != 0) return rc;
        if (g_pending_count != 0u && verifier != g_verifier) rc = write_again();
        g_verifier = verifier;
        if (rc == 0) rc = hold(r->header->nodeid, in.offset + done, data + done, wrote);
        if (rc != 0) return rc;
        done += wrote;
    }
    fuse_write_out_t *out = answer(sizeof(*out));
    out->size = done;
    return 0;
}

static int32_t do_flush(const request_t *r)
{
    return is_pending(r->header->nodeid) ? make_durable() : 0;
}

static int32_t do_release(const request_t *r)
{
    node_t *node = r->node;
    const int32_t rc = do_flush(r);
    if (node->open != 0u) {
        --node->open;
        --g_open_files;
    }
    if (node->open == 0u && node->hidden) {
        node->hidden = false;
        (void)nfs_remove(g_nfs, &node->hidden_in, node->hidden_name, false);
        recent_clear();
    }
    node_forget(node, 0u);
    return rc;
}

static int32_t do_space(void)
{
    nfs_space_t space;
    const int32_t rc = nfs_space(g_nfs, &space);
    if (rc != 0) return rc;
    fuse_statfs_out_t *out = answer(sizeof(*out));
    out->blocks = space.total / BLOCK;
    out->bfree = space.free / BLOCK;
    out->bavail = space.available / BLOCK;
    out->files = space.files;
    out->ffree = space.files_free;
    out->bsize = BLOCK;
    out->frsize = BLOCK;
    out->namelen = NFS_NAME_MAX;
    return 0;
}

static int32_t do_open_folder(void)
{
    for (uint32_t i = 0u; i < FOLDERS_MAX; ++i) {
        if (g_folders[i].used) continue;
        g_folders[i] = (folder_t){.used = true};
        fuse_open_out_t *out = answer(sizeof(*out));
        out->fh = i;
        return 0;
    }
    return ERROR_TOO_MANY;
}

static bool add_entry(const nfs_entry_t *entry, uint32_t most)
{
    const uint32_t length = (uint32_t)strlen(entry->name);
    const uint32_t size = ((uint32_t)sizeof(fuse_dirent_t) + length + 7u) & ~7u;
    if (g_out_size + size > most) return false;
    uint8_t *at = g_out + sizeof(fuse_out_header_t) + g_out_size;
    const fuse_dirent_t head = {
        .ino = entry->id, .off = entry->cookie, .namelen = length,
        .type = entry->attr.known ? shown_type(entry->attr.type) : 0u,
    };
    memset(at, 0, size);
    memcpy(at, &head, sizeof(head));
    memcpy(at + sizeof(head), entry->name, length);
    g_out_size += size;
    return true;
}

static int32_t do_read_folder(const request_t *r)
{
    static nfs_entry_t entry;
    fuse_read_in_t in;
    if (r->size < sizeof(in)) return ERROR_INVALID;
    memcpy(&in, r->body, sizeof(in));
    if (in.fh >= FOLDERS_MAX || in.size > MESSAGE_MAX / 2u) return ERROR_INVALID;
    uint64_t cookie = in.offset;
    bool end = false;
    g_out_size = 0u;
    while (g_out_size == 0u && !end) {
        const int32_t rc = nfs_list(g_nfs, &r->node->handle, cookie, &g_folders[in.fh].verifier);
        if (rc != 0) return rc;
        entry.cookie = cookie;
        bool room = true;
        while (nfs_next_entry(g_nfs, &entry, &end)) {
            room = room && add_entry(&entry, in.size);
            if (entry.has_handle && entry.attr.known) {
                recent_add(r->header->nodeid, entry.name, &entry.handle, &entry.attr);
            }
        }
        if (g_nfs->rpc.reply.bad || (entry.cookie == cookie && !end)) return ERROR_IO;
        cookie = entry.cookie;
        if (!room && g_out_size == 0u) return ERROR_INVALID;
    }
    return 0;
}

static int32_t do_close_folder(const request_t *r)
{
    fuse_release_in_t in;
    if (r->size < sizeof(in)) return ERROR_INVALID;
    memcpy(&in, r->body, sizeof(in));
    if (in.fh < FOLDERS_MAX) g_folders[in.fh].used = false;
    return 0;
}

static int32_t do_start(void)
{
    fuse_init_out_t *out = answer(sizeof(*out));
    out->major = FUSE_MAJOR;
    out->minor = FUSE_MINOR;
    out->max_write = WRITE_MAX;
    out->time_gran = 1u;
    return 0;
}

static int32_t perform(const request_t *r)
{
    const uint32_t opcode = r->header->opcode;
    if (opcode == FUSE_INIT) return do_start();
    if (opcode == FUSE_DESTROY) return make_durable();
    if (r->node == NULL) return ERROR_STALE;
    switch (opcode) {
    case FUSE_LOOKUP:     return do_lookup(r);
    case FUSE_GETATTR:    return show_current(r->node);
    case FUSE_SETATTR:    return do_set_attr(r);
    case FUSE_READLINK:   return do_read_link(r);
    case FUSE_SYMLINK:
    case FUSE_MKNOD:
    case FUSE_MKDIR:      return do_create(r, opcode);
    case FUSE_UNLINK:     return do_remove(r, false);
    case FUSE_RMDIR:      return do_remove(r, true);
    case FUSE_RENAME:     return do_rename(r);
    case FUSE_LINK:       return do_link(r);
    case FUSE_OPEN:       return do_open(r);
    case FUSE_READ:       return do_read(r);
    case FUSE_WRITE:      return do_write(r);
    case FUSE_FLUSH:      return do_flush(r);
    case FUSE_RELEASE:    return do_release(r);
    case FUSE_STATFS:     return do_space();
    case FUSE_OPENDIR:    return do_open_folder();
    case FUSE_READDIR:    return do_read_folder(r);
    case FUSE_RELEASEDIR: return do_close_folder(r);
    default:              return ERROR_NOT_SUPPORTED;
    }
}

bool serve_prepare(nfs_t *nfs, uint32_t local_uid, uint32_t local_gid)
{
    g_nfs = nfs;
    g_uid = local_uid;
    g_gid = local_gid;
    g_in = malloc(MESSAGE_MAX);
    g_out = malloc(MESSAGE_MAX);
    g_held = malloc(PENDING_BYTES);
    return g_in != NULL && g_out != NULL && g_held != NULL && nodes_start(&nfs->root);
}

void serve(int device)
{
    for (;;) {
        const ssize_t got = read(device, g_in, MESSAGE_MAX);
        if (got < (ssize_t)sizeof(fuse_in_header_t)) return;
        const fuse_in_header_t *header = (const fuse_in_header_t *)(const void *)g_in;
        const request_t r = {
            .header = header, .body = g_in + sizeof(*header),
            .size = (uint32_t)got - (uint32_t)sizeof(*header), .node = node_at(header->nodeid),
        };
        if (header->opcode == FUSE_FORGET) {
            fuse_forget_in_t in = {0u};
            if (r.size >= sizeof(in)) memcpy(&in, r.body, sizeof(in));
            if (r.node != NULL) node_forget(r.node, in.nlookup);
            continue;
        }
        g_out_size = 0u;
        const uint64_t unique = header->unique;
        const bool last = header->opcode == FUSE_DESTROY;
        const int32_t error = perform(&r);
        const fuse_out_header_t out = {
            .len = (uint32_t)sizeof(out) + (error == 0 ? g_out_size : 0u), .error = error,
            .unique = unique,
        };
        memcpy(g_out, &out, sizeof(out));
        (void)write(device, g_out, out.len);
        if (last) return;
    }
}
