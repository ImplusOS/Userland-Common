#pragma once

#include "xl.h"

#define JIT_HASH_BITS  15
#define JIT_IBTC_BITS  12
#define JIT_IBTC_SIZE  (1u << JIT_IBTC_BITS)

typedef struct jit_block {
    uint64_t pc;
    uint8_t *code;
    struct jit_block *hnext;
    uint32_t code_size;
    uint32_t redirect;
    uint32_t guest_len;
    uint16_t nsites, nimm;
    uint8_t ro;
    uint8_t dead;
} jit_block_t;

typedef struct {
    uint64_t pc;
    uint64_t host;
} jit_ibtc_t;

typedef struct jit_cache {

    uint64_t patch_site;
    uint64_t _r0[7];
    jit_ibtc_t ibtc[JIT_IBTC_SIZE];

    jit_block_t *hash[1u << JIT_HASH_BITS];
    uint8_t *code, *code_end, *code_cur, *code_base;
    uint8_t *meta, *meta_end, *meta_cur;
    jit_block_t **blocks;
    uint32_t nblocks, blocks_cap;
    uint64_t inval_seen;
    uint64_t lo_pc, hi_pc;
    int mt;
    int m32;
    uint32_t flushes;
    void *tramp[8];
    void *scratch;
} jit_cache_t;

#define JIT_IBTC_OFF 64u

jit_cache_t *jit_cache_get(gthread_t *t, size_t code_size, size_t meta_size,
                           void (*emit_tramp)(jit_cache_t *jc));

void jit_flush(jit_cache_t *jc);

bool jit_room(jit_cache_t *jc, size_t code_bytes, size_t meta_bytes);

void *jit_meta_alloc(jit_cache_t *jc, size_t n);
jit_block_t *jit_lookup(const jit_cache_t *jc, uint64_t pc);

void jit_insert(jit_cache_t *jc, jit_block_t *b);

void jit_kill(jit_cache_t *jc, jit_block_t *b);

jit_block_t *jit_find_host(const jit_cache_t *jc, uint64_t host_pc);

static inline uint32_t jit_ibtc_slot(uint64_t pc)
{
    return (uint32_t)((pc ^ (pc >> 12)) & (JIT_IBTC_SIZE - 1u));
}

static inline void jit_ibtc_set(jit_cache_t *jc, uint64_t pc, const void *host)
{
    jit_ibtc_t *e = &jc->ibtc[jit_ibtc_slot(pc)];
    e->pc = pc;
    e->host = (uint64_t)(uintptr_t)host;
}

void jit_replay_inval(jit_cache_t *jc);

void jit_host_sync(void *begin, void *end);
void jit_host_patch_jump(uint8_t *site, const uint8_t *target);
