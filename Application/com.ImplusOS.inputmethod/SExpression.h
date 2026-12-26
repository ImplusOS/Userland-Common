#pragma once

#include <stdint.h>

#define SEXP_NODES_MAX 4096u
#define SEXP_TEXT_MAX  65536u

typedef struct sexp {
    const char *text;
    struct sexp *first;
    struct sexp *next;
} sexp_t;

typedef struct {
    sexp_t   nodes[SEXP_NODES_MAX];
    uint32_t node_count;
    char     text[SEXP_TEXT_MAX];
    uint32_t text_used;
} sexp_pool_t;

const sexp_t *sexp_parse(sexp_pool_t *pool, const char *source);

const sexp_t *sexp_entry(const sexp_t *list, const char *key);
const sexp_t *sexp_lookup(const sexp_t *list, const char *key);
const sexp_t *sexp_rest(const sexp_t *entry);
const char *sexp_text(const sexp_t *node);
