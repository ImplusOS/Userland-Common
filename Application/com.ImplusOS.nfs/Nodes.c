#include "Nodes.h"

#include <stdlib.h>
#include <string.h>

#include "FuseProtocol.h"
#include "Process.h"

#define BUCKETS       4096u
#define FIRST_ROOM    256u
#define RECENT_SLOTS  2048u
#define RECENT_MS     3000u
#define HASH_START    0xCBF29CE484222325ull
#define HASH_FACTOR   0x100000001B3ull

typedef struct {
    uint64_t     until_ms;
    uint64_t     generation;
    uint64_t     folder;
    char         name[NFS_NAME_MAX + 1u];
    nfs_handle_t handle;
    nfs_attr_t   attr;
} recent_t;

static node_t  *g_buckets[BUCKETS];
static node_t **g_nodes;
static uint64_t g_room;
static uint64_t g_used = FUSE_ROOT_ID;
static uint64_t *g_free;
static uint64_t g_free_count;
static recent_t *g_recent;
static uint64_t g_generation;

static uint64_t hash(uint64_t value, const void *data, uint32_t size)
{
    const uint8_t *byte = data;
    for (uint32_t i = 0u; i < size; ++i) value = (value ^ byte[i]) * HASH_FACTOR;
    return value ^ (value >> 32);
}

static node_t **bucket(const nfs_handle_t *handle)
{
    return &g_buckets[hash(HASH_START, handle->data, handle->size) % BUCKETS];
}

static bool make_room(void)
{
    const uint64_t room = g_room != 0u ? g_room * 2u : FIRST_ROOM;
    node_t **nodes = realloc(g_nodes, room * sizeof(node_t *));
    if (nodes == NULL) return false;
    g_nodes = nodes;
    uint64_t *unused = realloc(g_free, room * sizeof(uint64_t));
    if (unused == NULL) return false;
    g_free = unused;
    g_room = room;
    return true;
}

node_t *node_known(const nfs_handle_t *handle)
{
    node_t *node = *bucket(handle);
    while (node != NULL && (node->handle.size != handle->size ||
                            memcmp(node->handle.data, handle->data, handle->size) != 0)) {
        node = node->next;
    }
    return node;
}

node_t *node_learn(const nfs_handle_t *handle)
{
    node_t *node = node_known(handle);
    if (node == NULL) {
        if (g_free_count == 0u && g_used >= g_room && !make_room()) return NULL;
        node = calloc(1u, sizeof(*node));
        if (node == NULL) return NULL;
        node->handle = *handle;
        node->id = g_free_count != 0u ? g_free[--g_free_count] : g_used++;
        g_nodes[node->id] = node;
        node_t **head = bucket(handle);
        node->next = *head;
        *head = node;
    }
    ++node->lookups;
    return node;
}

bool nodes_start(const nfs_handle_t *root)
{
    g_recent = calloc(RECENT_SLOTS, sizeof(*g_recent));
    return g_recent != NULL && make_room() && node_learn(root) != NULL;
}

node_t *node_at(uint64_t id)
{
    return id >= FUSE_ROOT_ID && id < g_used ? g_nodes[id] : NULL;
}

void node_forget(node_t *node, uint64_t lookups)
{
    node->lookups = lookups < node->lookups ? node->lookups - lookups : 0u;
    if (node->lookups != 0u || node->open != 0u || node->id == FUSE_ROOT_ID) return;
    node_t **at = bucket(&node->handle);
    while (*at != node) at = &(*at)->next;
    *at = node->next;
    g_nodes[node->id] = NULL;
    g_free[g_free_count++] = node->id;
    free(node);
}

static recent_t *slot(uint64_t folder, const char *name)
{
    return &g_recent[hash(HASH_START ^ folder, name, (uint32_t)strlen(name)) % RECENT_SLOTS];
}

void recent_add(uint64_t folder, const char *name, const nfs_handle_t *handle,
                const nfs_attr_t *attr)
{
    recent_t *r = slot(folder, name);
    r->until_ms = get_uptime_ms() + RECENT_MS;
    r->generation = g_generation;
    r->folder = folder;
    r->handle = *handle;
    r->attr = *attr;
    memcpy(r->name, name, strlen(name) + 1u);
}

bool recent_find(uint64_t folder, const char *name, nfs_handle_t *handle, nfs_attr_t *attr)
{
    const recent_t *r = slot(folder, name);
    if (r->until_ms <= get_uptime_ms() || r->generation != g_generation ||
        r->folder != folder || strcmp(r->name, name) != 0) {
        return false;
    }
    *handle = r->handle;
    *attr = r->attr;
    return true;
}

void recent_clear(void)
{
    ++g_generation;
}
