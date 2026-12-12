/*
 * SSE, SSE2, SSE3, MMX (the 0F xx opcodes that are not integer instructions),
 * and of the 0F 38 / 0F 3A maps SSSE3, SSE4.1, AES-NI, PCLMULQDQ and SSE4.2's
 * PCMPGTQ and CRC32 (the string compares are not implemented).
 *
 * Floating point runs on the host's FP unit, in the guest's rounding mode
 * (x86_mxcsr_apply loads MXCSR.RC/FZ into the host's control register), and
 * the host's sticky exception flags are folded back into MXCSR when the
 * guest reads it. Where IEEE leaves room and x86 and the host differ, the
 * x86 behaviour is reproduced explicitly:
 *   - a NaN result propagates the first NaN operand (quietened), and an
 *     invalid operation without NaN operands gives the negative "default"
 *     QNaN;
 *   - MIN/MAX return the second operand when either is NaN or both are zero;
 *   - float -> integer conversion that overflows (or of NaN) gives the
 *     "integer indefinite" 0x80..0.
 * MMX operates on mm[] -- separate from the x87 registers, which no code
 * that uses both relies on aliasing after EMMS.
 */

#include "x86.h"
#include "x86_ops.h"
#include "host.h"

enum { P_NONE, P_66, P_F3, P_F2 };

static inline uint32_t f2u(float f) { uint32_t u; __builtin_memcpy(&u, &f, 4); return u; }
static inline float u2f(uint32_t u) { float f; __builtin_memcpy(&f, &u, 4); return f; }
static inline uint64_t d2u(double d) { uint64_t u; __builtin_memcpy(&u, &d, 8); return u; }
static inline double u2d(uint64_t u) { double d; __builtin_memcpy(&d, &u, 8); return d; }

static inline float nanfix_f(float r, float a, float b)
{
    if (r == r) return r;
    if (a != a) return u2f(f2u(a) | 0x00400000u);
    if (b != b) return u2f(f2u(b) | 0x00400000u);
    return u2f(0xFFC00000u);
}

static inline double nanfix_d(double r, double a, double b)
{
    if (r == r) return r;
    if (a != a) return u2d(d2u(a) | 0x0008000000000000ULL);
    if (b != b) return u2d(d2u(b) | 0x0008000000000000ULL);
    return u2d(0xFFF8000000000000ULL);
}

static float fop_f(uint8_t op, float a, float b)
{
    float r;
    switch (op) {
    case 0x58: r = a + b; break;
    case 0x59: r = a * b; break;
    case 0x5C: r = a - b; break;
    case 0x5E: r = a / b; break;
    case 0x5D: return a < b ? a : b;
    case 0x5F: return a > b ? a : b;
    case 0x51: r = __builtin_sqrtf(b); return nanfix_f(r, b, b);
    case 0x52: r = 1.0f / __builtin_sqrtf(b); return nanfix_f(r, b, b);
    case 0x53: r = 1.0f / b; return nanfix_f(r, b, b);
    default: r = 0; break;
    }
    return nanfix_f(r, a, b);
}

static double fop_d(uint8_t op, double a, double b)
{
    double r;
    switch (op) {
    case 0x58: r = a + b; break;
    case 0x59: r = a * b; break;
    case 0x5C: r = a - b; break;
    case 0x5E: r = a / b; break;
    case 0x5D: return a < b ? a : b;
    case 0x5F: return a > b ? a : b;
    case 0x51: r = __builtin_sqrt(b); return nanfix_d(r, b, b);
    default: r = 0; break;
    }
    return nanfix_d(r, a, b);
}

static bool fcmp_pred(unsigned p, double a, double b)
{
    const bool un = a != a || b != b;
    switch (p & 7u) {
    case 0: return a == b;          /* EQ */
    case 1: return a < b;           /* LT */
    case 2: return a <= b;          /* LE */
    case 3: return un;              /* UNORD */
    case 4: return !(a == b);       /* NEQ */
    case 5: return !(a < b);        /* NLT */
    case 6: return !(a <= b);       /* NLE */
    default: return !un;            /* ORD */
    }
}

/* float -> int32/int64; trunc: toward zero, else in the current mode */
static int64_t cvt_to_int(double v, bool trunc, bool is64)
{
    double r = trunc ? __builtin_trunc(v) : __builtin_rint(v);
    if (is64) {
        if (!(r >= -9223372036854775808.0 && r < 9223372036854775808.0)) {
            return INT64_MIN;
        }
        return (int64_t)r;
    }
    if (!(r >= -2147483648.0 && r < 2147483648.0)) {
        return INT32_MIN;
    }
    return (int32_t)r;
}

static inline int8_t   sat_s8(int32_t v)  { return (int8_t)(v > 127 ? 127 : v < -128 ? -128 : v); }
static inline uint8_t  sat_u8(int32_t v)  { return (uint8_t)(v > 255 ? 255 : v < 0 ? 0 : v); }
static inline int16_t  sat_s16(int32_t v) { return (int16_t)(v > 32767 ? 32767 : v < -32768 ? -32768 : v); }
static inline uint16_t sat_u16(int32_t v) { return (uint16_t)(v > 65535 ? 65535 : v < 0 ? 0 : v); }

/* ---- operands -------------------------------------------------------------- */

/* the E operand as an XMM register or `bytes` of memory (rest zero) */
static void load_xe(insn_t *i, xmm_t *v, int bytes)
{
    if (i->mod == 3) {
        *v = i->c->xmm[i->rm];
    } else {
        memset(v, 0, sizeof(*v));
        mrd_n(x86_ea(i), v, (size_t)bytes);
    }
}

/* the E operand as an MMX register or 8 bytes of memory */
static void load_me(insn_t *i, xmm_t *v)
{
    memset(v, 0, sizeof(*v));
    if (i->mod == 3) {
        v->q[0] = i->c->mm[i->rm & 7u];
    } else {
        mrd_n(x86_ea(i), v, 8);
    }
}

/* ---- packed integer ops (MMX: n = 8, SSE2: n = 16) -------------------------- */

static bool int_op(uint8_t op, xmm_t *a, const xmm_t *b, int n)
{
    xmm_t r;
    memset(&r, 0, sizeof(r));
    const int nb = n, nw = n / 2, nd = n / 4, nq = n / 8;
    switch (op) {
    case 0x60: for (int k = 0; k < nb / 2; ++k) { r.b[2*k] = a->b[k]; r.b[2*k+1] = b->b[k]; } break;
    case 0x61: for (int k = 0; k < nw / 2; ++k) { r.w[2*k] = a->w[k]; r.w[2*k+1] = b->w[k]; } break;
    case 0x62: for (int k = 0; k < nd / 2; ++k) { r.d[2*k] = a->d[k]; r.d[2*k+1] = b->d[k]; } break;
    case 0x68: for (int k = 0; k < nb / 2; ++k) { r.b[2*k] = a->b[k + nb/2]; r.b[2*k+1] = b->b[k + nb/2]; } break;
    case 0x69: for (int k = 0; k < nw / 2; ++k) { r.w[2*k] = a->w[k + nw/2]; r.w[2*k+1] = b->w[k + nw/2]; } break;
    case 0x6A: for (int k = 0; k < nd / 2; ++k) { r.d[2*k] = a->d[k + nd/2]; r.d[2*k+1] = b->d[k + nd/2]; } break;
    case 0x6C: if (n != 16) return false; r.q[0] = a->q[0]; r.q[1] = b->q[0]; break;
    case 0x6D: if (n != 16) return false; r.q[0] = a->q[1]; r.q[1] = b->q[1]; break;
    case 0x63: for (int k = 0; k < nw; ++k) { r.sb[k] = sat_s8(a->sw[k]); r.sb[k + nw] = sat_s8(b->sw[k]); } break;
    case 0x67: for (int k = 0; k < nw; ++k) { r.b[k] = sat_u8(a->sw[k]); r.b[k + nw] = sat_u8(b->sw[k]); } break;
    case 0x6B: for (int k = 0; k < nd; ++k) { r.sw[k] = sat_s16(a->sd[k]); r.sw[k + nd] = sat_s16(b->sd[k]); } break;
    case 0x64: for (int k = 0; k < nb; ++k) r.b[k] = a->sb[k] > b->sb[k] ? 0xFF : 0; break;
    case 0x65: for (int k = 0; k < nw; ++k) r.w[k] = a->sw[k] > b->sw[k] ? 0xFFFF : 0; break;
    case 0x66: for (int k = 0; k < nd; ++k) r.d[k] = a->sd[k] > b->sd[k] ? 0xFFFFFFFFu : 0; break;
    case 0x74: for (int k = 0; k < nb; ++k) r.b[k] = a->b[k] == b->b[k] ? 0xFF : 0; break;
    case 0x75: for (int k = 0; k < nw; ++k) r.w[k] = a->w[k] == b->w[k] ? 0xFFFF : 0; break;
    case 0x76: for (int k = 0; k < nd; ++k) r.d[k] = a->d[k] == b->d[k] ? 0xFFFFFFFFu : 0; break;
    case 0xD1: case 0xD2: case 0xD3: case 0xE1: case 0xE2:
    case 0xF1: case 0xF2: case 0xF3: {
        uint64_t cnt = b->q[0];
        const int lane = (op & 3u) == 1u ? 16 : (op & 3u) == 2u ? 32 : 64;
        const bool left = op >= 0xF1, arith = op == 0xE1 || op == 0xE2;
        if (cnt >= (uint64_t)lane && !arith) break;
        unsigned s = cnt >= (uint64_t)lane ? (unsigned)lane - 1u : (unsigned)cnt;
        if (lane == 16) for (int k = 0; k < nw; ++k)
            r.w[k] = left ? (uint16_t)(a->w[k] << s) : arith ? (uint16_t)(a->sw[k] >> s) : (uint16_t)(a->w[k] >> s);
        else if (lane == 32) for (int k = 0; k < nd; ++k)
            r.d[k] = left ? a->d[k] << s : arith ? (uint32_t)(a->sd[k] >> s) : a->d[k] >> s;
        else for (int k = 0; k < nq; ++k)
            r.q[k] = left ? a->q[k] << s : a->q[k] >> s;
        break;
    }
    case 0xD4: for (int k = 0; k < nq; ++k) r.q[k] = a->q[k] + b->q[k]; break;
    case 0xFB: for (int k = 0; k < nq; ++k) r.q[k] = a->q[k] - b->q[k]; break;
    case 0xD5: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)((int32_t)a->sw[k] * b->sw[k]); break;
    case 0xE5: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)(((int32_t)a->sw[k] * b->sw[k]) >> 16); break;
    case 0xE4: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)(((uint32_t)a->w[k] * b->w[k]) >> 16); break;
    case 0xD8: for (int k = 0; k < nb; ++k) r.b[k] = sat_u8((int32_t)a->b[k] - b->b[k]); break;
    case 0xD9: for (int k = 0; k < nw; ++k) r.w[k] = sat_u16((int32_t)a->w[k] - b->w[k]); break;
    case 0xDC: for (int k = 0; k < nb; ++k) r.b[k] = sat_u8((int32_t)a->b[k] + b->b[k]); break;
    case 0xDD: for (int k = 0; k < nw; ++k) r.w[k] = sat_u16((int32_t)a->w[k] + b->w[k]); break;
    case 0xE8: for (int k = 0; k < nb; ++k) r.sb[k] = sat_s8((int32_t)a->sb[k] - b->sb[k]); break;
    case 0xE9: for (int k = 0; k < nw; ++k) r.sw[k] = sat_s16((int32_t)a->sw[k] - b->sw[k]); break;
    case 0xEC: for (int k = 0; k < nb; ++k) r.sb[k] = sat_s8((int32_t)a->sb[k] + b->sb[k]); break;
    case 0xED: for (int k = 0; k < nw; ++k) r.sw[k] = sat_s16((int32_t)a->sw[k] + b->sw[k]); break;
    case 0xDA: for (int k = 0; k < nb; ++k) r.b[k] = a->b[k] < b->b[k] ? a->b[k] : b->b[k]; break;
    case 0xDE: for (int k = 0; k < nb; ++k) r.b[k] = a->b[k] > b->b[k] ? a->b[k] : b->b[k]; break;
    case 0xEA: for (int k = 0; k < nw; ++k) r.sw[k] = a->sw[k] < b->sw[k] ? a->sw[k] : b->sw[k]; break;
    case 0xEE: for (int k = 0; k < nw; ++k) r.sw[k] = a->sw[k] > b->sw[k] ? a->sw[k] : b->sw[k]; break;
    case 0xDB: for (int k = 0; k < nq; ++k) r.q[k] = a->q[k] & b->q[k]; break;
    case 0xDF: for (int k = 0; k < nq; ++k) r.q[k] = ~a->q[k] & b->q[k]; break;
    case 0xEB: for (int k = 0; k < nq; ++k) r.q[k] = a->q[k] | b->q[k]; break;
    case 0xEF: for (int k = 0; k < nq; ++k) r.q[k] = a->q[k] ^ b->q[k]; break;
    case 0xE0: for (int k = 0; k < nb; ++k) r.b[k] = (uint8_t)((a->b[k] + b->b[k] + 1u) >> 1); break;
    case 0xE3: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)((a->w[k] + b->w[k] + 1u) >> 1); break;
    case 0xF4: for (int k = 0; k < nq; ++k) r.q[k] = (uint64_t)a->d[2*k] * b->d[2*k]; break;
    case 0xF5: for (int k = 0; k < nd; ++k)
                   r.sd[k] = (int32_t)a->sw[2*k] * b->sw[2*k] + (int32_t)a->sw[2*k+1] * b->sw[2*k+1];
               break;
    case 0xF6: for (int k = 0; k < nq; ++k) {
                   uint32_t s = 0;
                   for (int j = 0; j < 8; ++j) {
                       int dlt = (int)a->b[8*k+j] - (int)b->b[8*k+j];
                       s += (uint32_t)(dlt < 0 ? -dlt : dlt);
                   }
                   r.q[k] = s;
               }
               break;
    case 0xF8: for (int k = 0; k < nb; ++k) r.b[k] = (uint8_t)(a->b[k] - b->b[k]); break;
    case 0xF9: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)(a->w[k] - b->w[k]); break;
    case 0xFA: for (int k = 0; k < nd; ++k) r.d[k] = a->d[k] - b->d[k]; break;
    case 0xFC: for (int k = 0; k < nb; ++k) r.b[k] = (uint8_t)(a->b[k] + b->b[k]); break;
    case 0xFD: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)(a->w[k] + b->w[k]); break;
    case 0xFE: for (int k = 0; k < nd; ++k) r.d[k] = a->d[k] + b->d[k]; break;
    default:
        return false;
    }
    if (n == 8) {
        a->q[0] = r.q[0];
    } else {
        *a = r;
    }
    return true;
}

/* 0F 71/72/73: shift a register by an immediate */
static int shift_imm(insn_t *i, uint8_t op, int pfx, unsigned imm)
{
    if (i->mod != 3) {
        return X86_UD(i);
    }
    const unsigned sub = i->reg & 7u;
    const bool mmx = pfx == P_NONE;
    if (!mmx && pfx != P_66) {
        return X86_UD(i);
    }
    xmm_t v, cnt;
    memset(&v, 0, sizeof(v));
    memset(&cnt, 0, sizeof(cnt));
    if (mmx) v.q[0] = i->c->mm[i->rm & 7u]; else v = i->c->xmm[i->rm];
    if (op == 0x73 && (sub == 3u || sub == 7u)) {   /* PSRLDQ / PSLLDQ */
        if (mmx) return X86_UD(i);
        xmm_t r;
        memset(&r, 0, sizeof(r));
        unsigned s = imm > 16u ? 16u : imm;
        for (unsigned k = 0; k < 16u; ++k) {
            if (sub == 3u) { if (k + s < 16u) r.b[k] = v.b[k + s]; }
            else if (k >= s) r.b[k] = v.b[k - s];
        }
        i->c->xmm[i->rm] = r;
        return 0;
    }
    uint8_t eq;
    if (op == 0x71) eq = sub == 2u ? 0xD1 : sub == 4u ? 0xE1 : sub == 6u ? 0xF1 : 0;
    else if (op == 0x72) eq = sub == 2u ? 0xD2 : sub == 4u ? 0xE2 : sub == 6u ? 0xF2 : 0;
    else eq = sub == 2u ? 0xD3 : sub == 6u ? 0xF3 : 0;
    if (eq == 0) {
        return X86_UD(i);
    }
    cnt.q[0] = imm;
    (void)int_op(eq, &v, &cnt, mmx ? 8 : 16);
    if (mmx) i->c->mm[i->rm & 7u] = v.q[0]; else i->c->xmm[i->rm] = v;
    return 0;
}

/* ---- MXCSR <-> the host FP unit ------------------------------------------------ */

#if defined(__aarch64__)
static inline uint64_t rd_fpcr(void) { uint64_t v; __asm__ volatile("mrs %0, fpcr" : "=r"(v)); return v; }
static inline void wr_fpcr(uint64_t v) { __asm__ volatile("msr fpcr, %0" :: "r"(v)); }
static inline uint64_t rd_fpsr(void) { uint64_t v; __asm__ volatile("mrs %0, fpsr" : "=r"(v)); return v; }
static inline void wr_fpsr(uint64_t v) { __asm__ volatile("msr fpsr, %0" :: "r"(v)); }

void x86_mxcsr_apply(x86cpu_t *c)
{
    static const uint64_t rmode[4] = { 0u, 2u, 1u, 3u };   /* RN, RM, RP, RZ */
    uint64_t fpcr = rd_fpcr() & ~((3ULL << 22) | (1ULL << 24));
    fpcr |= rmode[(c->mxcsr >> 13) & 3u] << 22;
    if ((c->mxcsr & 0x8040u) != 0u) {
        fpcr |= 1ULL << 24;     /* FTZ or DAZ -> flush-to-zero */
    }
    wr_fpcr(fpcr);
    uint64_t fpsr = rd_fpsr() & ~0x9FULL;
    const uint32_t m = c->mxcsr;
    if (m & 0x01u) fpsr |= 0x01u;   /* IE -> IOC */
    if (m & 0x04u) fpsr |= 0x02u;   /* ZE -> DZC */
    if (m & 0x08u) fpsr |= 0x04u;   /* OE -> OFC */
    if (m & 0x10u) fpsr |= 0x08u;   /* UE -> UFC */
    if (m & 0x20u) fpsr |= 0x10u;   /* PE -> IXC */
    if (m & 0x02u) fpsr |= 0x80u;   /* DE -> IDC */
    wr_fpsr(fpsr);
    c->mxcsr_host = c->mxcsr;
}

void x86_mxcsr_collect(x86cpu_t *c)
{
    uint64_t fpsr = rd_fpsr();
    uint32_t f = 0;
    if (fpsr & 0x01u) f |= 0x01u;
    if (fpsr & 0x02u) f |= 0x04u;
    if (fpsr & 0x04u) f |= 0x08u;
    if (fpsr & 0x08u) f |= 0x10u;
    if (fpsr & 0x10u) f |= 0x20u;
    if (fpsr & 0x80u) f |= 0x02u;
    c->mxcsr = (c->mxcsr & ~0x3Fu) | f;
}
#else
void x86_mxcsr_apply(x86cpu_t *c) { c->mxcsr_host = c->mxcsr; }
void x86_mxcsr_collect(x86cpu_t *c) { (void)c; }
#endif

/* ---- 0F 38 / 0F 3A: SSSE3, AES-NI, PCLMULQDQ ---------------------------------
 * CPUID reports SSSE3, and AES-NI and PCLMULQDQ when the host has AES and
 * PMULL (x86_cpuid); the JIT runs those as the host instructions and these
 * are the reference forms. Also here, unreported: the SSE4.1 inserts and
 * extracts. Every CPU with AES-NI has SSE4.1, and AES-NI code relies on it
 * without asking -- the CTR loops of OpenSSL, BoringSSL and ring insert the
 * counter with PINSRD. */

static const uint8_t k_aes_sbox[256] = {
    0x63, 0x7c, 0x77, 0x7b, 0xf2, 0x6b, 0x6f, 0xc5, 0x30, 0x01, 0x67, 0x2b, 0xfe, 0xd7, 0xab, 0x76,
    0xca, 0x82, 0xc9, 0x7d, 0xfa, 0x59, 0x47, 0xf0, 0xad, 0xd4, 0xa2, 0xaf, 0x9c, 0xa4, 0x72, 0xc0,
    0xb7, 0xfd, 0x93, 0x26, 0x36, 0x3f, 0xf7, 0xcc, 0x34, 0xa5, 0xe5, 0xf1, 0x71, 0xd8, 0x31, 0x15,
    0x04, 0xc7, 0x23, 0xc3, 0x18, 0x96, 0x05, 0x9a, 0x07, 0x12, 0x80, 0xe2, 0xeb, 0x27, 0xb2, 0x75,
    0x09, 0x83, 0x2c, 0x1a, 0x1b, 0x6e, 0x5a, 0xa0, 0x52, 0x3b, 0xd6, 0xb3, 0x29, 0xe3, 0x2f, 0x84,
    0x53, 0xd1, 0x00, 0xed, 0x20, 0xfc, 0xb1, 0x5b, 0x6a, 0xcb, 0xbe, 0x39, 0x4a, 0x4c, 0x58, 0xcf,
    0xd0, 0xef, 0xaa, 0xfb, 0x43, 0x4d, 0x33, 0x85, 0x45, 0xf9, 0x02, 0x7f, 0x50, 0x3c, 0x9f, 0xa8,
    0x51, 0xa3, 0x40, 0x8f, 0x92, 0x9d, 0x38, 0xf5, 0xbc, 0xb6, 0xda, 0x21, 0x10, 0xff, 0xf3, 0xd2,
    0xcd, 0x0c, 0x13, 0xec, 0x5f, 0x97, 0x44, 0x17, 0xc4, 0xa7, 0x7e, 0x3d, 0x64, 0x5d, 0x19, 0x73,
    0x60, 0x81, 0x4f, 0xdc, 0x22, 0x2a, 0x90, 0x88, 0x46, 0xee, 0xb8, 0x14, 0xde, 0x5e, 0x0b, 0xdb,
    0xe0, 0x32, 0x3a, 0x0a, 0x49, 0x06, 0x24, 0x5c, 0xc2, 0xd3, 0xac, 0x62, 0x91, 0x95, 0xe4, 0x79,
    0xe7, 0xc8, 0x37, 0x6d, 0x8d, 0xd5, 0x4e, 0xa9, 0x6c, 0x56, 0xf4, 0xea, 0x65, 0x7a, 0xae, 0x08,
    0xba, 0x78, 0x25, 0x2e, 0x1c, 0xa6, 0xb4, 0xc6, 0xe8, 0xdd, 0x74, 0x1f, 0x4b, 0xbd, 0x8b, 0x8a,
    0x70, 0x3e, 0xb5, 0x66, 0x48, 0x03, 0xf6, 0x0e, 0x61, 0x35, 0x57, 0xb9, 0x86, 0xc1, 0x1d, 0x9e,
    0xe1, 0xf8, 0x98, 0x11, 0x69, 0xd9, 0x8e, 0x94, 0x9b, 0x1e, 0x87, 0xe9, 0xce, 0x55, 0x28, 0xdf,
    0x8c, 0xa1, 0x89, 0x0d, 0xbf, 0xe6, 0x42, 0x68, 0x41, 0x99, 0x2d, 0x0f, 0xb0, 0x54, 0xbb, 0x16,
};

static const uint8_t k_aes_isbox[256] = {
    0x52, 0x09, 0x6a, 0xd5, 0x30, 0x36, 0xa5, 0x38, 0xbf, 0x40, 0xa3, 0x9e, 0x81, 0xf3, 0xd7, 0xfb,
    0x7c, 0xe3, 0x39, 0x82, 0x9b, 0x2f, 0xff, 0x87, 0x34, 0x8e, 0x43, 0x44, 0xc4, 0xde, 0xe9, 0xcb,
    0x54, 0x7b, 0x94, 0x32, 0xa6, 0xc2, 0x23, 0x3d, 0xee, 0x4c, 0x95, 0x0b, 0x42, 0xfa, 0xc3, 0x4e,
    0x08, 0x2e, 0xa1, 0x66, 0x28, 0xd9, 0x24, 0xb2, 0x76, 0x5b, 0xa2, 0x49, 0x6d, 0x8b, 0xd1, 0x25,
    0x72, 0xf8, 0xf6, 0x64, 0x86, 0x68, 0x98, 0x16, 0xd4, 0xa4, 0x5c, 0xcc, 0x5d, 0x65, 0xb6, 0x92,
    0x6c, 0x70, 0x48, 0x50, 0xfd, 0xed, 0xb9, 0xda, 0x5e, 0x15, 0x46, 0x57, 0xa7, 0x8d, 0x9d, 0x84,
    0x90, 0xd8, 0xab, 0x00, 0x8c, 0xbc, 0xd3, 0x0a, 0xf7, 0xe4, 0x58, 0x05, 0xb8, 0xb3, 0x45, 0x06,
    0xd0, 0x2c, 0x1e, 0x8f, 0xca, 0x3f, 0x0f, 0x02, 0xc1, 0xaf, 0xbd, 0x03, 0x01, 0x13, 0x8a, 0x6b,
    0x3a, 0x91, 0x11, 0x41, 0x4f, 0x67, 0xdc, 0xea, 0x97, 0xf2, 0xcf, 0xce, 0xf0, 0xb4, 0xe6, 0x73,
    0x96, 0xac, 0x74, 0x22, 0xe7, 0xad, 0x35, 0x85, 0xe2, 0xf9, 0x37, 0xe8, 0x1c, 0x75, 0xdf, 0x6e,
    0x47, 0xf1, 0x1a, 0x71, 0x1d, 0x29, 0xc5, 0x89, 0x6f, 0xb7, 0x62, 0x0e, 0xaa, 0x18, 0xbe, 0x1b,
    0xfc, 0x56, 0x3e, 0x4b, 0xc6, 0xd2, 0x79, 0x20, 0x9a, 0xdb, 0xc0, 0xfe, 0x78, 0xcd, 0x5a, 0xf4,
    0x1f, 0xdd, 0xa8, 0x33, 0x88, 0x07, 0xc7, 0x31, 0xb1, 0x12, 0x10, 0x59, 0x27, 0x80, 0xec, 0x5f,
    0x60, 0x51, 0x7f, 0xa9, 0x19, 0xb5, 0x4a, 0x0d, 0x2d, 0xe5, 0x7a, 0x9f, 0x93, 0xc9, 0x9c, 0xef,
    0xa0, 0xe0, 0x3b, 0x4d, 0xae, 0x2a, 0xf5, 0xb0, 0xc8, 0xeb, 0xbb, 0x3c, 0x83, 0x53, 0x99, 0x61,
    0x17, 0x2b, 0x04, 0x7e, 0xba, 0x77, 0xd6, 0x26, 0xe1, 0x69, 0x14, 0x63, 0x55, 0x21, 0x0c, 0x7d,
};

static inline uint8_t gf_x2(uint8_t v) { return (uint8_t)((v << 1) ^ ((v & 0x80u) != 0u ? 0x1Bu : 0u)); }

static uint8_t gf_mul(uint8_t a, uint8_t b)
{
    uint8_t r = 0;
    while (b != 0u) {
        if ((b & 1u) != 0u) r ^= a;
        a = gf_x2(a);
        b >>= 1;
    }
    return r;
}

/* (Inv)ShiftRows then (Inv)SubBytes; byte r of column c is b[4c + r] */
static void aes_shift_sub(xmm_t *s, bool inv)
{
    xmm_t t;
    for (unsigned c = 0; c < 4u; ++c) {
        for (unsigned r = 0; r < 4u; ++r) {
            const unsigned from = inv ? (c + 4u - r) & 3u : (c + r) & 3u;
            const uint8_t v = s->b[4u * from + r];
            t.b[4u * c + r] = inv ? k_aes_isbox[v] : k_aes_sbox[v];
        }
    }
    *s = t;
}

/* (Inv)MixColumns */
static void aes_mix(xmm_t *s, bool inv)
{
    static const uint8_t fwd[4] = { 2, 3, 1, 1 }, bwd[4] = { 14, 11, 13, 9 };
    const uint8_t *m = inv ? bwd : fwd;
    for (unsigned c = 0; c < 4u; ++c) {
        uint8_t a[4];
        memcpy(a, &s->b[4u * c], 4);
        for (unsigned r = 0; r < 4u; ++r) {
            uint8_t v = 0;
            for (unsigned k = 0; k < 4u; ++k) v ^= gf_mul(a[k], m[(k + 4u - r) & 3u]);
            s->b[4u * c + r] = v;
        }
    }
}

static uint32_t aes_subword(uint32_t w)
{
    return (uint32_t)k_aes_sbox[w & 0xFFu] | (uint32_t)k_aes_sbox[(w >> 8) & 0xFFu] << 8 |
           (uint32_t)k_aes_sbox[(w >> 16) & 0xFFu] << 16 | (uint32_t)k_aes_sbox[w >> 24] << 24;
}

/* carry-less 64 x 64 -> 128 */
static void clmul64(uint64_t a, uint64_t b, uint64_t *lo, uint64_t *hi)
{
    uint64_t l = 0, h = 0;
    for (unsigned k = 0; k < 64u; ++k) {
        if (((b >> k) & 1u) != 0u) {
            l ^= a << k;
            if (k != 0u) h ^= a >> (64u - k);
        }
    }
    *lo = l;
    *hi = h;
}

/* SSSE3 0F 38 00..0B and 1C..1E on n bytes (MMX 8, XMM 16): a = a op b */
static void ssse3_op(uint8_t op, xmm_t *a, const xmm_t *b, int n)
{
    xmm_t r;
    memset(&r, 0, sizeof(r));
    const int nw = n / 2, nd = n / 4;
    switch (op) {
    case 0x00:  /* PSHUFB */
        for (int k = 0; k < n; ++k) r.b[k] = (b->b[k] & 0x80u) != 0u ? 0u : a->b[b->b[k] & (n - 1)];
        break;
    case 0x01: case 0x03: case 0x05: case 0x07: /* PHADDW PHADDSW PHSUBW PHSUBSW */
        for (int k = 0; k < nw; ++k) {
            const xmm_t *s = k < nw / 2 ? a : b;
            const int j = 2 * (k % (nw / 2));
            const int32_t v = op <= 0x03 ? (int32_t)s->sw[j] + s->sw[j + 1] : (int32_t)s->sw[j] - s->sw[j + 1];
            r.w[k] = (op == 0x03 || op == 0x07) ? (uint16_t)sat_s16(v) : (uint16_t)v;
        }
        break;
    case 0x02: case 0x06:                       /* PHADDD PHSUBD */
        for (int k = 0; k < nd; ++k) {
            const xmm_t *s = k < nd / 2 ? a : b;
            const int j = 2 * (k % (nd / 2));
            r.d[k] = op == 0x02 ? s->d[j] + s->d[j + 1] : s->d[j] - s->d[j + 1];
        }
        break;
    case 0x04:  /* PMADDUBSW */
        for (int k = 0; k < nw; ++k) {
            r.sw[k] = sat_s16((int32_t)a->b[2*k] * b->sb[2*k] + (int32_t)a->b[2*k+1] * b->sb[2*k+1]);
        }
        break;
    case 0x08: for (int k = 0; k < n; ++k) r.b[k] = b->sb[k] < 0 ? (uint8_t)-a->b[k] : b->sb[k] == 0 ? 0u : a->b[k]; break;
    case 0x09: for (int k = 0; k < nw; ++k) r.w[k] = b->sw[k] < 0 ? (uint16_t)-a->w[k] : b->sw[k] == 0 ? 0u : a->w[k]; break;
    case 0x0A: for (int k = 0; k < nd; ++k) r.d[k] = b->sd[k] < 0 ? 0u - a->d[k] : b->sd[k] == 0 ? 0u : a->d[k]; break;
    case 0x0B:  /* PMULHRSW */
        for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)(((((int32_t)a->sw[k] * b->sw[k]) >> 14) + 1) >> 1);
        break;
    case 0x1C: for (int k = 0; k < n; ++k) r.b[k] = (uint8_t)(b->sb[k] < 0 ? -b->sb[k] : b->sb[k]); break;
    case 0x1D: for (int k = 0; k < nw; ++k) r.w[k] = (uint16_t)(b->sw[k] < 0 ? -(int32_t)b->sw[k] : b->sw[k]); break;
    default:   for (int k = 0; k < nd; ++k) r.d[k] = b->sd[k] < 0 ? 0u - b->d[k] : b->d[k]; break;
    }
    if (n == 8) {
        a->q[0] = r.q[0];
    } else {
        *a = r;
    }
}

/* ROUNDPS/PD/SS/SD: imm bit 2 takes the mode from MXCSR (the host's
 * FPCR follows it, x86_mxcsr_apply), else bits 1:0 name it. */
static double round_imm(double v, unsigned imm)
{
    if ((imm & 4u) != 0u) {
        return __builtin_rint(v);
    }
    switch (imm & 3u) {
    case 0: return __builtin_roundeven(v);
    case 1: return __builtin_floor(v);
    case 2: return __builtin_ceil(v);
    default: return __builtin_trunc(v);
    }
}

/* SSE4.1 (and SSE4.2's PCMPGTQ) in the 0F 38 map, 66 prefix. CPUID does not
 * report SSE4.1 -- software that checks keeps to its SSSE3 paths -- but it
 * does report PCLMULQDQ (when the host has PMULL), and no real CPU has that
 * without SSE4.1 and SSE4.2, so code that checks only for CLMUL uses them:
 * FFmpeg's CLMUL CRC (libffmpeg.so in Electron) runs a PBLENDVB, and
 * Discord's renderer died of it (SIGILL, status 132) right after login,
 * when the gateway said HELLO. Returns 1 when `op` is not one of them. */
static int sse41_38(insn_t *i, uint8_t op)
{
    x86cpu_t *c = i->c;
    xmm_t *G = &c->xmm[i->reg];
    xmm_t s, r;
    switch (op) {
    case 0x10: case 0x14: case 0x15: {  /* PBLENDVB BLENDVPS BLENDVPD: mask in XMM0 */
        load_xe(i, &s, 16);
        const xmm_t m = c->xmm[0];
        r = *G;
        if (op == 0x10) {
            for (int k = 0; k < 16; ++k) if ((m.b[k] & 0x80u) != 0u) r.b[k] = s.b[k];
        } else if (op == 0x14) {
            for (int k = 0; k < 4; ++k) if ((m.d[k] >> 31) != 0u) r.d[k] = s.d[k];
        } else {
            for (int k = 0; k < 2; ++k) if ((m.q[k] >> 63) != 0u) r.q[k] = s.q[k];
        }
        *G = r;
        return 0;
    }
    case 0x17: {    /* PTEST: ZF = !(G & E), CF = !(~G & E), the rest clear */
        load_xe(i, &s, 16);
        uint64_t f = 0;
        if (((G->q[0] & s.q[0]) | (G->q[1] & s.q[1])) == 0u) f |= F_ZF;
        if (((~G->q[0] & s.q[0]) | (~G->q[1] & s.q[1])) == 0u) f |= F_CF;
        x86_set_flags(c, f);
        return 0;
    }
    case 0x20: case 0x21: case 0x22: case 0x23: case 0x24: case 0x25:   /* PMOVSX */
    case 0x30: case 0x31: case 0x32: case 0x33: case 0x34: case 0x35: { /* PMOVZX */
        static const int src_bytes[6] = { 8, 4, 2, 8, 4, 8 };
        const int k = op & 7;
        const bool sx = op < 0x30;
        load_xe(i, &s, src_bytes[k]);
        memset(&r, 0, sizeof(r));
        switch (k) {
        case 0: for (int j = 0; j < 8; ++j) r.w[j] = sx ? (uint16_t)(int16_t)s.sb[j] : s.b[j]; break;
        case 1: for (int j = 0; j < 4; ++j) r.d[j] = sx ? (uint32_t)(int32_t)s.sb[j] : s.b[j]; break;
        case 2: for (int j = 0; j < 2; ++j) r.q[j] = sx ? (uint64_t)(int64_t)s.sb[j] : s.b[j]; break;
        case 3: for (int j = 0; j < 4; ++j) r.d[j] = sx ? (uint32_t)(int32_t)s.sw[j] : s.w[j]; break;
        case 4: for (int j = 0; j < 2; ++j) r.q[j] = sx ? (uint64_t)(int64_t)s.sw[j] : s.w[j]; break;
        default: for (int j = 0; j < 2; ++j) r.q[j] = sx ? (uint64_t)(int64_t)s.sd[j] : s.d[j]; break;
        }
        *G = r;
        return 0;
    }
    case 0x2A:      /* MOVNTDQA: a load (the hint is meaningless here) */
        if (i->mod == 3) return X86_UD(i);
        load_xe(i, G, 16);
        return 0;
    default:
        break;
    }
    if (!((op >= 0x28 && op <= 0x2B) || op == 0x37 || (op >= 0x38 && op <= 0x41))) {
        return 1;
    }
    load_xe(i, &s, 16);
    const xmm_t a = *G;
    memset(&r, 0, sizeof(r));
    switch (op) {
    case 0x28:      /* PMULDQ */
        r.sq[0] = (int64_t)a.sd[0] * s.sd[0];
        r.sq[1] = (int64_t)a.sd[2] * s.sd[2];
        break;
    case 0x29: for (int k = 0; k < 2; ++k) r.q[k] = a.q[k] == s.q[k] ? ~0ull : 0u; break;   /* PCMPEQQ */
    case 0x37: for (int k = 0; k < 2; ++k) r.q[k] = a.sq[k] > s.sq[k] ? ~0ull : 0u; break;  /* PCMPGTQ */
    case 0x2B:      /* PACKUSDW */
        for (int k = 0; k < 4; ++k) {
            r.w[k] = sat_u16(a.sd[k]);
            r.w[4 + k] = sat_u16(s.sd[k]);
        }
        break;
    case 0x38: for (int k = 0; k < 16; ++k) r.sb[k] = a.sb[k] < s.sb[k] ? a.sb[k] : s.sb[k]; break; /* PMINSB */
    case 0x39: for (int k = 0; k < 4; ++k) r.sd[k] = a.sd[k] < s.sd[k] ? a.sd[k] : s.sd[k]; break;  /* PMINSD */
    case 0x3A: for (int k = 0; k < 8; ++k) r.w[k] = a.w[k] < s.w[k] ? a.w[k] : s.w[k]; break;      /* PMINUW */
    case 0x3B: for (int k = 0; k < 4; ++k) r.d[k] = a.d[k] < s.d[k] ? a.d[k] : s.d[k]; break;      /* PMINUD */
    case 0x3C: for (int k = 0; k < 16; ++k) r.sb[k] = a.sb[k] > s.sb[k] ? a.sb[k] : s.sb[k]; break; /* PMAXSB */
    case 0x3D: for (int k = 0; k < 4; ++k) r.sd[k] = a.sd[k] > s.sd[k] ? a.sd[k] : s.sd[k]; break;  /* PMAXSD */
    case 0x3E: for (int k = 0; k < 8; ++k) r.w[k] = a.w[k] > s.w[k] ? a.w[k] : s.w[k]; break;      /* PMAXUW */
    case 0x3F: for (int k = 0; k < 4; ++k) r.d[k] = a.d[k] > s.d[k] ? a.d[k] : s.d[k]; break;      /* PMAXUD */
    case 0x40: for (int k = 0; k < 4; ++k) r.d[k] = a.d[k] * s.d[k]; break;                        /* PMULLD */
    default: {      /* 0x41 PHMINPOSUW: the smallest word of E and its index */
        unsigned at = 0;
        for (unsigned k = 1; k < 8; ++k) if (s.w[k] < s.w[at]) at = k;
        r.w[0] = s.w[at];
        r.w[1] = (uint16_t)at;
        break;
    }
    }
    *G = r;
    return 0;
}

/* SSE4.1 in the 0F 3A map, 66 prefix (see sse41_38). 1 when not one. */
static int sse41_3a(insn_t *i, uint8_t op, unsigned imm)
{
    x86cpu_t *c = i->c;
    xmm_t *G = &c->xmm[i->reg];
    xmm_t s, r;
    switch (op) {
    case 0x08: case 0x09: case 0x0A: case 0x0B: {  /* ROUNDPS ROUNDPD ROUNDSS ROUNDSD */
        const bool scalar = op >= 0x0A, dbl = (op & 1u) != 0u;
        load_xe(i, &s, scalar ? (dbl ? 8 : 4) : 16);
        r = scalar ? *G : s;
        const int n = scalar ? 1 : (dbl ? 2 : 4);
        for (int k = 0; k < n; ++k) {
            if (dbl) r.fd[k] = nanfix_d(round_imm(s.fd[k], imm), s.fd[k], s.fd[k]);
            else r.f[k] = nanfix_f((float)round_imm((double)s.f[k], imm), s.f[k], s.f[k]);
        }
        *G = r;
        return 0;
    }
    case 0x0C: case 0x0D: case 0x0E: {             /* BLENDPS BLENDPD PBLENDW */
        load_xe(i, &s, 16);
        r = *G;
        if (op == 0x0C) {
            for (int k = 0; k < 4; ++k) if ((imm >> k) & 1u) r.d[k] = s.d[k];
        } else if (op == 0x0D) {
            for (int k = 0; k < 2; ++k) if ((imm >> k) & 1u) r.q[k] = s.q[k];
        } else {
            for (int k = 0; k < 8; ++k) if ((imm >> k) & 1u) r.w[k] = s.w[k];
        }
        *G = r;
        return 0;
    }
    case 0x21: {    /* INSERTPS */
        const uint32_t v = i->mod == 3 ? c->xmm[i->rm].d[(imm >> 6) & 3u]
                                       : (uint32_t)mrd(x86_ea(i), 4);
        r = *G;
        r.d[(imm >> 4) & 3u] = v;
        for (int k = 0; k < 4; ++k) if ((imm >> k) & 1u) r.d[k] = 0u;
        *G = r;
        return 0;
    }
    case 0x40: {    /* DPPS: the sum is ((p0 + p1) + (p2 + p3)), as Intel orders it */
        load_xe(i, &s, 16);
        float p[4];
        for (int k = 0; k < 4; ++k) p[k] = ((imm >> (4 + k)) & 1u) ? fop_f(0x59, G->f[k], s.f[k]) : 0.0f;
        const float sum = fop_f(0x58, fop_f(0x58, p[0], p[1]), fop_f(0x58, p[2], p[3]));
        for (int k = 0; k < 4; ++k) r.f[k] = ((imm >> k) & 1u) ? sum : 0.0f;
        *G = r;
        return 0;
    }
    case 0x41: {    /* DPPD */
        load_xe(i, &s, 16);
        double p[2];
        for (int k = 0; k < 2; ++k) p[k] = ((imm >> (4 + k)) & 1u) ? fop_d(0x59, G->fd[k], s.fd[k]) : 0.0;
        const double sum = fop_d(0x58, p[0], p[1]);
        for (int k = 0; k < 2; ++k) r.fd[k] = ((imm >> k) & 1u) ? sum : 0.0;
        *G = r;
        return 0;
    }
    case 0x42: {    /* MPSADBW */
        load_xe(i, &s, 16);
        const unsigned a0 = ((imm >> 2) & 1u) * 4u, b0 = (imm & 3u) * 4u;
        for (unsigned j = 0; j < 8; ++j) {
            unsigned sum = 0;
            for (unsigned k = 0; k < 4; ++k) {
                const int d = (int)G->b[a0 + j + k] - (int)s.b[b0 + k];
                sum += (unsigned)(d < 0 ? -d : d);
            }
            r.w[j] = (uint16_t)sum;
        }
        *G = r;
        return 0;
    }
    default:
        return 1;
    }
}

/* The 3-byte opcodes, with ModRM and the immediate already decoded into `i`
 * (map: 0x38 or 0x3A) -- also what the JIT calls for those it does not run
 * natively. */
int x86_sse3_body(insn_t *i, uint8_t map, uint8_t op, unsigned imm)
{
    x86cpu_t *c = i->c;
    const int pfx = i->rep == 0xF3 ? P_F3 : i->rep == 0xF2 ? P_F2 : i->p66 ? P_66 : P_NONE;
    xmm_t *G = &c->xmm[i->reg];
    xmm_t s, r;

    if (pfx == P_F2 && map == 0x38 && (op == 0xF0 || op == 0xF1)) {
        /* CRC32 (SSE4.2, CRC-32C). Not reported either, but every CPU with
         * PCLMULQDQ -- which is reported -- has it, and code that keys on
         * the one uses the other (see sse41_38). The result is 32 bits,
         * zero-extended, whatever the source size. */
        const int sz = op == 0xF0 ? 1 : REX_W(i) ? 8 : i->p66 ? 2 : 4;
        const uint64_t v = i->mod == 3 ? x86_rd(c, i->rm, sz, i->rex != 0u)
                                       : mrd(x86_ea(i), (int)sz);
        uint32_t crc = (uint32_t)c->r[i->reg];
        for (int k = 0; k < sz; ++k) {
            crc ^= (uint8_t)(v >> (8 * k));
            for (int b = 0; b < 8; ++b) {
                crc = (crc >> 1) ^ (0x82F63B78u & (0u - (crc & 1u)));
            }
        }
        c->r[i->reg] = crc;
        return 0;
    }
    if (pfx == P_F2 || pfx == P_F3) {
        return X86_UD(i);
    }
    if (map == 0x38) {
        if (op <= 0x0Bu || (op >= 0x1Cu && op <= 0x1Eu)) {
            if (pfx == P_NONE) {            /* the MMX forms */
                memset(&r, 0, sizeof(r));
                r.q[0] = c->mm[i->reg & 7u];
                load_me(i, &s);
                ssse3_op(op, &r, &s, 8);
                c->mm[i->reg & 7u] = r.q[0];
            } else {
                load_xe(i, &s, 16);
                ssse3_op(op, G, &s, 16);
            }
            return 0;
        }
        if (pfx != P_66) {
            return X86_UD(i);
        }
        switch (op) {
        case 0xDB:  /* AESIMC */
            load_xe(i, &s, 16);
            aes_mix(&s, true);
            *G = s;
            return 0;
        case 0xDC: case 0xDD: case 0xDE: case 0xDF: {  /* AESENC(LAST), AESDEC(LAST) */
            const bool dec = op >= 0xDE, last = (op & 1u) != 0u;
            load_xe(i, &s, 16);
            r = *G;
            aes_shift_sub(&r, dec);
            if (!last) aes_mix(&r, dec);
            r.q[0] ^= s.q[0];
            r.q[1] ^= s.q[1];
            *G = r;
            return 0;
        }
        default: {
            const int rc = sse41_38(i, op);
            return rc == 1 ? X86_UD(i) : rc;
        }
        }
    }

    if (op == 0x0F) {           /* PALIGNR: (G:E) >> 8 * imm */
        uint8_t t[32];
        const unsigned n = pfx == P_NONE ? 8u : 16u;
        memset(&r, 0, sizeof(r));
        if (pfx == P_NONE) {
            load_me(i, &s);
            memcpy(t, &s, 8);
            memcpy(t + 8, &c->mm[i->reg & 7u], 8);
        } else {
            load_xe(i, &s, 16);
            memcpy(t, &s, 16);
            memcpy(t + 16, G, 16);
        }
        for (unsigned k = 0; k < n; ++k) {
            if (imm + k < 2u * n) r.b[k] = t[imm + k];
        }
        if (pfx == P_NONE) c->mm[i->reg & 7u] = r.q[0]; else *G = r;
        return 0;
    }
    if (pfx != P_66) {
        return X86_UD(i);
    }
    switch (op) {
    case 0x14: case 0x15: case 0x16: case 0x17: {  /* PEXTRB PEXTRW PEXTRD/Q EXTRACTPS */
        const int n = op == 0x14 ? 1 : op == 0x15 ? 2 : (op == 0x16 && REX_W(i)) ? 8 : 4;
        uint64_t v;
        switch (n) {
        case 1: v = G->b[imm & 15u]; break;
        case 2: v = G->w[imm & 7u]; break;
        case 8: v = G->q[imm & 1u]; break;
        default: v = G->d[imm & 3u]; break;
        }
        if (i->mod == 3) c->r[i->rm] = v;   /* zero-extended */
        else mwr(x86_ea(i), n, v);
        return 0;
    }
    case 0x20:  /* PINSRB */
        G->b[imm & 15u] = (uint8_t)(i->mod == 3 ? c->r[i->rm] : mrd(x86_ea(i), 1));
        return 0;
    case 0x22:  /* PINSRD / PINSRQ */
        if (REX_W(i)) G->q[imm & 1u] = i->mod == 3 ? c->r[i->rm] : mrd(x86_ea(i), 8);
        else G->d[imm & 3u] = (uint32_t)(i->mod == 3 ? c->r[i->rm] : mrd(x86_ea(i), 4));
        return 0;
    case 0x44: {    /* PCLMULQDQ */
        uint64_t lo, hi;
        load_xe(i, &s, 16);
        clmul64(G->q[imm & 1u], s.q[(imm >> 4) & 1u], &lo, &hi);
        G->q[0] = lo;
        G->q[1] = hi;
        return 0;
    }
    case 0xDF: {    /* AESKEYGENASSIST */
        load_xe(i, &s, 16);
        const uint32_t x1 = aes_subword(s.d[1]), x3 = aes_subword(s.d[3]);
        G->d[0] = x1;
        G->d[1] = ((x1 >> 8) | (x1 << 24)) ^ imm;
        G->d[2] = x3;
        G->d[3] = ((x3 >> 8) | (x3 << 24)) ^ imm;
        return 0;
    }
    default: {
        const int rc = sse41_3a(i, op, imm);
        return rc == 1 ? X86_UD(i) : rc;
    }
    }
}

/* ---- the dispatcher ------------------------------------------------------------ */

bool x86_sse_has_imm8(uint8_t op);
bool x86_sse_has_imm8(uint8_t op)
{
    return op == 0x70 || op == 0x71 || op == 0x72 || op == 0x73 ||
           op == 0xC2 || op == 0xC4 || op == 0xC5 || op == 0xC6;
}

int x86_sse(insn_t *i, uint8_t op)
{
    x86cpu_t *c = i->c;

    if (op == 0x77) {           /* EMMS */
        return 0;
    }
    if (op == 0x38 || op == 0x3A) {
        const uint8_t op3 = fetch8(i);
        x86_modrm(i);
        const unsigned imm = op == 0x3A ? fetch8(i) : 0u;
        return x86_sse3_body(i, op, op3, imm);
    }
    if (op < 0x10 || (op >= 0x20 && op < 0x28) ||
        (op >= 0x30 && op < 0x40) || (op >= 0x78 && op <= 0x7B) || op == 0xFF) {
        return X86_UD(i);       /* VMX, ... are not reported */
    }
    x86_modrm(i);
    unsigned imm = x86_sse_has_imm8(op) ? fetch8(i) : 0u;
    (void)c;
    return x86_sse_body(i, op, imm);
}

/* The instruction proper, with ModRM and the immediate already decoded
 * into `i` -- also what the block engine (x86_block.c) calls with
 * operands it decoded once. */
int x86_sse_body(insn_t *i, uint8_t op, unsigned imm)
{
    x86cpu_t *c = i->c;
    const int pfx = i->rep == 0xF3 ? P_F3 : i->rep == 0xF2 ? P_F2 : i->p66 ? P_66 : P_NONE;
    xmm_t *G = &c->xmm[i->reg];
    xmm_t s;

    switch (op) {
    case 0x10: /* MOVUPS/MOVUPD/MOVSS/MOVSD load */
        if (pfx == P_F3 || pfx == P_F2) {
            const int n = pfx == P_F3 ? 4 : 8;
            if (i->mod == 3) {
                if (n == 4) G->d[0] = c->xmm[i->rm].d[0]; else G->q[0] = c->xmm[i->rm].q[0];
            } else {
                load_xe(i, &s, n);
                *G = s;
            }
        } else {
            load_xe(i, &s, 16);
            *G = s;
        }
        return 0;
    case 0x11: case 0x29: case 0x2B: case 0xE7: /* stores */
        if (op == 0xE7 && pfx == P_NONE) {          /* MOVNTQ */
            if (i->mod == 3) return X86_UD(i);
            mwr(x86_ea(i), 8, c->mm[i->reg & 7u]);
            return 0;
        }
        if (op == 0x11 && (pfx == P_F3 || pfx == P_F2)) {
            const int n = pfx == P_F3 ? 4 : 8;
            if (i->mod == 3) {
                if (n == 4) c->xmm[i->rm].d[0] = G->d[0]; else c->xmm[i->rm].q[0] = G->q[0];
            } else {
                mwr_n(x86_ea(i), G, (size_t)n);
            }
            return 0;
        }
        if (i->mod == 3) {
            if (op == 0x2B || op == 0xE7) return X86_UD(i);
            c->xmm[i->rm] = *G;
        } else {
            mwr_n(x86_ea(i), G, 16);
        }
        return 0;
    case 0x28: case 0x6F: /* MOVAPS/MOVAPD, MOVQ mm / MOVDQA / MOVDQU */
        if (op == 0x6F && pfx == P_NONE) {
            load_me(i, &s);
            c->mm[i->reg & 7u] = s.q[0];
            return 0;
        }
        if (op == 0x6F && pfx == P_F2) return X86_UD(i);
        load_xe(i, &s, 16);
        *G = s;
        return 0;
    case 0x7F:
        if (pfx == P_NONE) {
            if (i->mod == 3) c->mm[i->rm & 7u] = c->mm[i->reg & 7u];
            else mwr(x86_ea(i), 8, c->mm[i->reg & 7u]);
            return 0;
        }
        if (pfx == P_F2) return X86_UD(i);
        if (i->mod == 3) c->xmm[i->rm] = *G; else mwr_n(x86_ea(i), G, 16);
        return 0;
    case 0xF0:  /* LDDQU */
        if (pfx != P_F2 || i->mod == 3) return X86_UD(i);
        load_xe(i, &s, 16);
        *G = s;
        return 0;
    case 0x12: case 0x13: case 0x16: case 0x17: {
        const bool high = op >= 0x16;
        if (op == 0x13 || op == 0x17) {     /* store a half */
            if (i->mod == 3 || pfx >= P_F3) return X86_UD(i);
            mwr(x86_ea(i), 8, G->q[high ? 1 : 0]);
            return 0;
        }
        if (pfx == P_F2) {                  /* MOVDDUP */
            if (high) return X86_UD(i);
            load_xe(i, &s, 8);
            G->q[0] = s.q[0];
            G->q[1] = s.q[0];
            return 0;
        }
        if (pfx == P_F3) {                  /* MOVSLDUP / MOVSHDUP */
            load_xe(i, &s, 16);
            int o = high ? 1 : 0;
            xmm_t r;
            r.d[0] = r.d[1] = s.d[o];
            r.d[2] = r.d[3] = s.d[2 + o];
            *G = r;
            return 0;
        }
        if (i->mod == 3) {
            if (pfx == P_66) return X86_UD(i);
            if (high) G->q[1] = c->xmm[i->rm].q[0];      /* MOVLHPS */
            else G->q[0] = c->xmm[i->rm].q[1];           /* MOVHLPS */
            return 0;
        }
        G->q[high ? 1 : 0] = mrd(x86_ea(i), 8);
        return 0;
    }
    case 0x14: case 0x15: { /* UNPCKL/HPS, UNPCKL/HPD */
        load_xe(i, &s, 16);
        xmm_t a = *G, r;
        if (pfx == P_66) {
            r.q[0] = op == 0x14 ? a.q[0] : a.q[1];
            r.q[1] = op == 0x14 ? s.q[0] : s.q[1];
        } else if (pfx == P_NONE) {
            int o = op == 0x14 ? 0 : 2;
            r.d[0] = a.d[o]; r.d[1] = s.d[o]; r.d[2] = a.d[o + 1]; r.d[3] = s.d[o + 1];
        } else {
            return X86_UD(i);
        }
        *G = r;
        return 0;
    }
    case 0x2A: { /* CVTPI2PS/PD, CVTSI2SS/SD */
        if (pfx == P_F3 || pfx == P_F2) {
            int64_t v;
            if (i->mod == 3) {
                v = REX_W(i) ? (int64_t)c->r[i->rm] : (int32_t)c->r[i->rm];
            } else {
                uint64_t a = x86_ea(i);
                v = REX_W(i) ? (int64_t)mrd(a, 8) : (int32_t)mrd(a, 4);
            }
            if (pfx == P_F3) G->f[0] = (float)v; else G->fd[0] = (double)v;
            return 0;
        }
        load_me(i, &s);
        if (pfx == P_NONE) { G->f[0] = (float)s.sd[0]; G->f[1] = (float)s.sd[1]; }
        else { G->fd[0] = (double)s.sd[0]; G->fd[1] = (double)s.sd[1]; }
        return 0;
    }
    case 0x2C: case 0x2D: { /* CVT(T)SS2SI/SD2SI, CVT(T)PS2PI/PD2PI */
        const bool trunc = op == 0x2C;
        if (pfx == P_F3 || pfx == P_F2) {
            load_xe(i, &s, pfx == P_F3 ? 4 : 8);
            double v = pfx == P_F3 ? (double)s.f[0] : s.fd[0];
            int64_t r = cvt_to_int(v, trunc, REX_W(i));
            if (REX_W(i)) c->r[i->reg] = (uint64_t)r;
            else c->r[i->reg] = (uint32_t)r;
            return 0;
        }
        load_xe(i, &s, pfx == P_NONE ? 8 : 16);
        xmm_t r;
        memset(&r, 0, sizeof(r));
        for (int k = 0; k < 2; ++k) {
            double v = pfx == P_NONE ? (double)s.f[k] : s.fd[k];
            r.sd[k] = (int32_t)cvt_to_int(v, trunc, false);
        }
        c->mm[i->reg & 7u] = r.q[0];
        return 0;
    }
    case 0x2E: case 0x2F: { /* (U)COMISS/SD */
        if (pfx >= P_F3) return X86_UD(i);
        load_xe(i, &s, pfx == P_NONE ? 4 : 8);
        double a = pfx == P_NONE ? (double)G->f[0] : G->fd[0];
        double b = pfx == P_NONE ? (double)s.f[0] : s.fd[0];
        uint64_t f;
        if (a != a || b != b) f = F_ZF | F_PF | F_CF;
        else if (a < b) f = F_CF;
        else if (a == b) f = F_ZF;
        else f = 0;
        x86_set_flags(c, f);
        return 0;
    }
    case 0x50: { /* MOVMSKPS/PD */
        if (i->mod != 3 || pfx >= P_F3) return X86_UD(i);
        xmm_t *v = &c->xmm[i->rm];
        uint64_t m = 0;
        if (pfx == P_NONE) for (int k = 0; k < 4; ++k) m |= (uint64_t)(v->d[k] >> 31) << k;
        else for (int k = 0; k < 2; ++k) m |= (v->q[k] >> 63) << k;
        c->r[i->reg] = m;
        return 0;
    }
    case 0x51: case 0x52: case 0x53: case 0x58: case 0x59:
    case 0x5C: case 0x5D: case 0x5E: case 0x5F: {
        if (pfx == P_F3) {
            load_xe(i, &s, 4);
            G->f[0] = fop_f(op, G->f[0], s.f[0]);
        } else if (pfx == P_F2) {
            if (op == 0x52 || op == 0x53) return X86_UD(i);
            load_xe(i, &s, 8);
            G->fd[0] = fop_d(op, G->fd[0], s.fd[0]);
        } else if (pfx == P_NONE) {
            load_xe(i, &s, 16);
            for (int k = 0; k < 4; ++k) G->f[k] = fop_f(op, G->f[k], s.f[k]);
        } else {
            if (op == 0x52 || op == 0x53) return X86_UD(i);
            load_xe(i, &s, 16);
            for (int k = 0; k < 2; ++k) G->fd[k] = fop_d(op, G->fd[k], s.fd[k]);
        }
        return 0;
    }
    case 0x54: case 0x55: case 0x56: case 0x57: { /* AND, ANDN, OR, XOR */
        if (pfx >= P_F3) return X86_UD(i);
        load_xe(i, &s, 16);
        for (int k = 0; k < 2; ++k) {
            uint64_t a = G->q[k], b = s.q[k];
            G->q[k] = op == 0x54 ? a & b : op == 0x55 ? ~a & b : op == 0x56 ? a | b : a ^ b;
        }
        return 0;
    }
    case 0x7C: case 0x7D: case 0xD0: { /* SSE3: HADDPx, HSUBPx, ADDSUBPx */
        if (pfx != P_66 && pfx != P_F2) return X86_UD(i);
        load_xe(i, &s, 16);
        const xmm_t a = *G;
        xmm_t r;
        if (pfx == P_66) {          /* double */
            if (op == 0xD0) {
                r.fd[0] = nanfix_d(a.fd[0] - s.fd[0], a.fd[0], s.fd[0]);
                r.fd[1] = nanfix_d(a.fd[1] + s.fd[1], a.fd[1], s.fd[1]);
            } else {
                const bool sub = op == 0x7D;
                r.fd[0] = nanfix_d(sub ? a.fd[0] - a.fd[1] : a.fd[0] + a.fd[1], a.fd[0], a.fd[1]);
                r.fd[1] = nanfix_d(sub ? s.fd[0] - s.fd[1] : s.fd[0] + s.fd[1], s.fd[0], s.fd[1]);
            }
        } else {                    /* single */
            if (op == 0xD0) {
                for (int k = 0; k < 4; ++k) {
                    float x = (k & 1) ? a.f[k] + s.f[k] : a.f[k] - s.f[k];
                    r.f[k] = nanfix_f(x, a.f[k], s.f[k]);
                }
            } else {
                const bool sub = op == 0x7D;
                for (int k = 0; k < 2; ++k) {
                    float x0 = a.f[2 * k], x1 = a.f[2 * k + 1];
                    float y0 = s.f[2 * k], y1 = s.f[2 * k + 1];
                    r.f[k] = nanfix_f(sub ? x0 - x1 : x0 + x1, x0, x1);
                    r.f[2 + k] = nanfix_f(sub ? y0 - y1 : y0 + y1, y0, y1);
                }
            }
        }
        *G = r;
        return 0;
    }
    case 0x5A: { /* CVTPS2PD, CVTPD2PS, CVTSS2SD, CVTSD2SS */
        xmm_t r = *G;
        switch (pfx) {
        case P_NONE: load_xe(i, &s, 8); r.fd[0] = (double)s.f[0]; r.fd[1] = (double)s.f[1]; break;
        case P_66: load_xe(i, &s, 16); r.f[0] = (float)s.fd[0]; r.f[1] = (float)s.fd[1]; r.q[1] = 0; break;
        case P_F3: load_xe(i, &s, 4); r.fd[0] = (double)s.f[0]; break;
        default: load_xe(i, &s, 8); r.f[0] = (float)s.fd[0]; break;
        }
        *G = r;
        return 0;
    }
    case 0x5B: { /* CVTDQ2PS, CVTPS2DQ, CVTTPS2DQ */
        load_xe(i, &s, 16);
        xmm_t r;
        for (int k = 0; k < 4; ++k) {
            if (pfx == P_NONE) r.f[k] = (float)s.sd[k];
            else if (pfx == P_66) r.sd[k] = (int32_t)cvt_to_int(s.f[k], false, false);
            else if (pfx == P_F3) r.sd[k] = (int32_t)cvt_to_int(s.f[k], true, false);
            else return X86_UD(i);
        }
        *G = r;
        return 0;
    }
    case 0xE6: { /* CVTTPD2DQ, CVTDQ2PD, CVTPD2DQ */
        xmm_t r;
        memset(&r, 0, sizeof(r));
        if (pfx == P_F3) {
            load_xe(i, &s, 8);
            r.fd[0] = (double)s.sd[0];
            r.fd[1] = (double)s.sd[1];
        } else if (pfx == P_66 || pfx == P_F2) {
            load_xe(i, &s, 16);
            r.sd[0] = (int32_t)cvt_to_int(s.fd[0], pfx == P_66, false);
            r.sd[1] = (int32_t)cvt_to_int(s.fd[1], pfx == P_66, false);
        } else {
            return X86_UD(i);
        }
        *G = r;
        return 0;
    }
    case 0x6E: { /* MOVD/MOVQ mm/xmm, r/m */
        uint64_t v;
        if (i->mod == 3) v = REX_W(i) ? c->r[i->rm] : (uint32_t)c->r[i->rm];
        else v = mrd(x86_ea(i), REX_W(i) ? 8 : 4);
        if (pfx == P_NONE) {
            c->mm[i->reg & 7u] = v;
        } else if (pfx == P_66) {
            G->q[0] = v;
            G->q[1] = 0;
        } else {
            return X86_UD(i);
        }
        return 0;
    }
    case 0x7E: {
        if (pfx == P_F3) {     /* MOVQ xmm, xmm/m64 */
            load_xe(i, &s, 8);
            G->q[0] = s.q[0];
            G->q[1] = 0;
            return 0;
        }
        uint64_t v;
        if (pfx == P_NONE) v = c->mm[i->reg & 7u];
        else if (pfx == P_66) v = G->q[0];
        else return X86_UD(i);
        if (!REX_W(i)) v = (uint32_t)v;
        if (i->mod == 3) c->r[i->rm] = v;
        else mwr(x86_ea(i), REX_W(i) ? 8 : 4, v);
        return 0;
    }
    case 0xD6: { /* MOVQ xmm/m64, xmm */
        if (pfx != P_66) return X86_UD(i);
        if (i->mod == 3) {
            c->xmm[i->rm].q[0] = G->q[0];
            c->xmm[i->rm].q[1] = 0;
        } else {
            mwr(x86_ea(i), 8, G->q[0]);
        }
        return 0;
    }
    case 0x70: { /* PSHUFW, PSHUFD, PSHUFHW, PSHUFLW */
        xmm_t r;
        if (pfx == P_NONE) {
            load_me(i, &s);
            memset(&r, 0, sizeof(r));
            for (int k = 0; k < 4; ++k) r.w[k] = s.w[(imm >> (2 * k)) & 3u];
            c->mm[i->reg & 7u] = r.q[0];
            return 0;
        }
        load_xe(i, &s, 16);
        r = s;
        if (pfx == P_66) {
            for (int k = 0; k < 4; ++k) r.d[k] = s.d[(imm >> (2 * k)) & 3u];
        } else if (pfx == P_F3) {
            for (int k = 0; k < 4; ++k) r.w[4 + k] = s.w[4 + ((imm >> (2 * k)) & 3u)];
        } else {
            for (int k = 0; k < 4; ++k) r.w[k] = s.w[(imm >> (2 * k)) & 3u];
        }
        *G = r;
        return 0;
    }
    case 0x71: case 0x72: case 0x73:
        return shift_imm(i, op, pfx, imm);
    case 0xC2: { /* CMPPS/PD/SS/SD */
        if (pfx == P_F3) {
            load_xe(i, &s, 4);
            G->d[0] = fcmp_pred(imm, G->f[0], s.f[0]) ? 0xFFFFFFFFu : 0;
        } else if (pfx == P_F2) {
            load_xe(i, &s, 8);
            G->q[0] = fcmp_pred(imm, G->fd[0], s.fd[0]) ? ~0ULL : 0;
        } else if (pfx == P_NONE) {
            load_xe(i, &s, 16);
            for (int k = 0; k < 4; ++k) G->d[k] = fcmp_pred(imm, G->f[k], s.f[k]) ? 0xFFFFFFFFu : 0;
        } else {
            load_xe(i, &s, 16);
            for (int k = 0; k < 2; ++k) G->q[k] = fcmp_pred(imm, G->fd[k], s.fd[k]) ? ~0ULL : 0;
        }
        return 0;
    }
    case 0xC3: { /* MOVNTI */
        if (i->mod == 3 || pfx != P_NONE) return X86_UD(i);
        int n = REX_W(i) ? 8 : 4;
        mwr(x86_ea(i), n, n == 8 ? c->r[i->reg] : (uint32_t)c->r[i->reg]);
        return 0;
    }
    case 0xC4: { /* PINSRW */
        uint64_t v = i->mod == 3 ? c->r[i->rm] : mrd(x86_ea(i), 2);
        if (pfx == P_NONE) {
            xmm_t m;
            m.q[0] = c->mm[i->reg & 7u];
            m.w[imm & 3u] = (uint16_t)v;
            c->mm[i->reg & 7u] = m.q[0];
        } else if (pfx == P_66) {
            G->w[imm & 7u] = (uint16_t)v;
        } else {
            return X86_UD(i);
        }
        return 0;
    }
    case 0xC5: { /* PEXTRW */
        if (i->mod != 3) return X86_UD(i);
        if (pfx == P_NONE) {
            xmm_t m;
            m.q[0] = c->mm[i->rm & 7u];
            c->r[i->reg] = m.w[imm & 3u];
        } else if (pfx == P_66) {
            c->r[i->reg] = c->xmm[i->rm].w[imm & 7u];
        } else {
            return X86_UD(i);
        }
        return 0;
    }
    case 0xC6: { /* SHUFPS/SHUFPD */
        load_xe(i, &s, 16);
        xmm_t a = *G, r;
        if (pfx == P_NONE) {
            r.d[0] = a.d[imm & 3u];
            r.d[1] = a.d[(imm >> 2) & 3u];
            r.d[2] = s.d[(imm >> 4) & 3u];
            r.d[3] = s.d[(imm >> 6) & 3u];
        } else if (pfx == P_66) {
            r.q[0] = a.q[imm & 1u];
            r.q[1] = s.q[(imm >> 1) & 1u];
        } else {
            return X86_UD(i);
        }
        *G = r;
        return 0;
    }
    case 0xD7: { /* PMOVMSKB */
        if (i->mod != 3) return X86_UD(i);
        uint64_t m = 0;
        if (pfx == P_NONE) {
            xmm_t v;
            v.q[0] = c->mm[i->rm & 7u];
            for (int k = 0; k < 8; ++k) m |= (uint64_t)(v.b[k] >> 7) << k;
        } else if (pfx == P_66) {
            for (int k = 0; k < 16; ++k) m |= (uint64_t)(c->xmm[i->rm].b[k] >> 7) << k;
        } else {
            return X86_UD(i);
        }
        c->r[i->reg] = m;
        return 0;
    }
    case 0xF7: { /* MASKMOVQ / MASKMOVDQU */
        if (i->mod != 3) return X86_UD(i);
        xmm_t v, m;
        int n;
        if (pfx == P_NONE) {
            v.q[0] = c->mm[i->reg & 7u];
            m.q[0] = c->mm[i->rm & 7u];
            n = 8;
        } else if (pfx == P_66) {
            v = *G;
            m = c->xmm[i->rm];
            n = 16;
        } else {
            return X86_UD(i);
        }
        uint64_t a = i->adsz32 ? (uint32_t)c->r[RDI] : c->r[RDI];
        if (i->seg == 4) a += c->fs_base;
        if (i->seg == 5) a += c->gs_base;
        for (int k = 0; k < n; ++k) {
            if (m.b[k] & 0x80u) mwr(a + (uint64_t)k, 1, v.b[k]);
        }
        return 0;
    }
    default:
        break;
    }

    /* packed integer ops */
    if ((op >= 0x60 && op <= 0x6D) || (op >= 0x74 && op <= 0x76) ||
        (op >= 0xD1 && op <= 0xFE)) {
        xmm_t a;
        if (pfx == P_NONE) {
            load_me(i, &s);
            memset(&a, 0, sizeof(a));
            a.q[0] = c->mm[i->reg & 7u];
            if (!int_op(op, &a, &s, 8)) return X86_UD(i);
            c->mm[i->reg & 7u] = a.q[0];
            return 0;
        }
        if (pfx != P_66) {
            return X86_UD(i);
        }
        load_xe(i, &s, 16);
        a = *G;
        if (!int_op(op, &a, &s, 16)) return X86_UD(i);
        *G = a;
        return 0;
    }
    return X86_UD(i);
}
