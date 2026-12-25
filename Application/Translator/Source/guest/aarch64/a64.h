#pragma once

#include "xl.h"

typedef union {
    uint8_t  b[16];
    int8_t   sb[16];
    uint16_t h[8];
    int16_t  sh[8];
    uint32_t s[4];
    int32_t  ss[4];
    uint64_t d[2];
    int64_t  sd[2];
    float    f[4];
    double   fd[2];
} vreg_t;

#define A64_ZR   31u
#define A64_SP   32u
#define A64_DISCARD 33u

typedef struct {
    uint64_t x[34];
    uint64_t pc;
    uint32_t nzcv;
    uint32_t fpcr;
    uint32_t fpsr;
    uint32_t _pad;
    uint64_t tpidr;
    _Alignas(16) vreg_t v[32];

    uint64_t excl_addr;
    uint64_t excl_val[2];
    uint32_t excl_size;
    uint32_t _pad2;
} a64cpu_t;

#define A64(t) ((a64cpu_t *)(void *)(t)->cpu)

#define NZCV_N 0x80000000u
#define NZCV_Z 0x40000000u
#define NZCV_C 0x20000000u
#define NZCV_V 0x10000000u

#define BITS(w, hi, lo) (((w) >> (lo)) & ((1u << ((hi) - (lo) + 1)) - 1u))
#define BIT(w, n) (((w) >> (n)) & 1u)

static inline int64_t sext(uint64_t v, unsigned bits)
{
    const uint64_t m = 1ULL << (bits - 1);
    v &= bits == 64 ? ~0ULL : ((1ULL << bits) - 1ULL);
    return (int64_t)((v ^ m) - m);
}

static inline uint64_t ld_n(uint64_t a, int n)
{
    switch (n) {
    case 1: return *(const uint8_t *)(uintptr_t)a;
    case 2: { uint16_t v; __builtin_memcpy(&v, (const void *)(uintptr_t)a, 2); return v; }
    case 4: { uint32_t v; __builtin_memcpy(&v, (const void *)(uintptr_t)a, 4); return v; }
    default: { uint64_t v; __builtin_memcpy(&v, (const void *)(uintptr_t)a, 8); return v; }
    }
}

static inline void st_n(uint64_t a, int n, uint64_t v)
{
    switch (n) {
    case 1: *(uint8_t *)(uintptr_t)a = (uint8_t)v; break;
    case 2: { uint16_t x = (uint16_t)v; __builtin_memcpy((void *)(uintptr_t)a, &x, 2); break; }
    case 4: { uint32_t x = (uint32_t)v; __builtin_memcpy((void *)(uintptr_t)a, &x, 4); break; }
    default: __builtin_memcpy((void *)(uintptr_t)a, &v, 8); break;
    }
}

int a64_fault(gthread_t *t, int sig, int code, uint64_t addr);
#define A64_UD(t) a64_fault((t), XL_SIGILL, XL_ILL_ILLOPC, A64(t)->pc)

int a64_simd_dp(gthread_t *t, uint32_t w);
int a64_simd_ldst(gthread_t *t, uint32_t w, uint64_t addr, int size_log2,
                  bool load, int rt);
int a64_simd_ldst_multi(gthread_t *t, uint32_t w);

double a64_fop2_d(const a64cpu_t *c, unsigned op, double a, double b);
float a64_fop2_f(const a64cpu_t *c, unsigned op, float a, float b);

void a64_fpcr_apply(a64cpu_t *c);

void a64_fpsr_collect(a64cpu_t *c);
