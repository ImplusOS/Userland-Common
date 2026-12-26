#include "SExpression.h"

#include <stdbool.h>
#include <stddef.h>
#include <string.h>

#define DEPTH_MAX 32u

static sexp_t *new_node(sexp_pool_t *pool)
{
    if (pool->node_count >= SEXP_NODES_MAX) return NULL;
    sexp_t *node = &pool->nodes[pool->node_count++];
    memset(node, 0, sizeof(*node));
    return node;
}

static bool put(sexp_pool_t *pool, char c)
{
    if (pool->text_used >= SEXP_TEXT_MAX) return false;
    pool->text[pool->text_used++] = c;
    return true;
}

static const char *read_atom(sexp_pool_t *pool, const char *p, sexp_t *node)
{
    node->text = pool->text + pool->text_used;
    if (*p == '"') {
        for (++p; *p != '\0' && *p != '"'; ++p) {
            if (*p == '\\' && p[1] != '\0') ++p;
            if (!put(pool, *p)) return NULL;
        }
        if (*p != '"') return NULL;
        ++p;
    } else {
        while (*p != '\0' && *p != ' ' && *p != '(' && *p != ')') {
            if (!put(pool, *p++)) return NULL;
        }
    }
    return put(pool, '\0') ? p : NULL;
}

const sexp_t *sexp_parse(sexp_pool_t *pool, const char *source)
{
    pool->node_count = 0u;
    pool->text_used = 0u;
    sexp_t **tail[DEPTH_MAX];
    sexp_t *root = NULL;
    uint32_t depth = 0u;
    tail[0] = &root;
    for (const char *p = source; p != NULL && *p != '\0';) {
        if (*p == ' ' || *p == '\r') {
            ++p;
        } else if (*p == ')') {
            if (depth == 0u) return NULL;
            --depth;
            ++p;
        } else if (*p == '.' && p[1] == ' ') {
            ++p;
        } else {
            sexp_t *node = new_node(pool);
            if (node == NULL) return NULL;
            *tail[depth] = node;
            tail[depth] = &node->next;
            if (*p == '(') {
                if (++depth >= DEPTH_MAX) return NULL;
                tail[depth] = &node->first;
                ++p;
            } else {
                p = read_atom(pool, p, node);
                if (p == NULL) return NULL;
            }
        }
    }
    return depth == 0u ? root : NULL;
}

const sexp_t *sexp_entry(const sexp_t *list, const char *key)
{
    if (list == NULL) return NULL;
    for (const sexp_t *entry = list->first; entry != NULL; entry = entry->next) {
        if (entry->first != NULL && entry->first->text != NULL &&
            strcmp(entry->first->text, key) == 0) return entry;
    }
    return NULL;
}

const sexp_t *sexp_rest(const sexp_t *entry)
{
    return entry != NULL && entry->first != NULL ? entry->first->next : NULL;
}

const sexp_t *sexp_lookup(const sexp_t *list, const char *key)
{
    return sexp_rest(sexp_entry(list, key));
}

const char *sexp_text(const sexp_t *node)
{
    return node != NULL ? node->text : NULL;
}
