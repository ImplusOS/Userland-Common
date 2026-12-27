#pragma once

#include <stdbool.h>
#include <stdint.h>

#include "Nfs.h"

typedef struct node {
    struct node *next;
    uint64_t     id;
    uint64_t     lookups;
    nfs_handle_t handle;
    uint32_t     open;
    bool         hidden;
    char         hidden_name[24];
    nfs_handle_t hidden_in;
    nfs_time_t   seen_mtime;
    uint64_t     seen_size;
} node_t;

bool nodes_start(const nfs_handle_t *root);
node_t *node_at(uint64_t id);
node_t *node_learn(const nfs_handle_t *handle);
node_t *node_known(const nfs_handle_t *handle);
void node_forget(node_t *node, uint64_t lookups);

void recent_add(uint64_t folder, const char *name, const nfs_handle_t *handle,
                const nfs_attr_t *attr);
bool recent_find(uint64_t folder, const char *name, nfs_handle_t *handle, nfs_attr_t *attr);
void recent_clear(void);
