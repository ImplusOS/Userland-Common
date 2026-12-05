/* x86 memory-model stress: message passing without fences (TSO orders the
 * stores, and the loads) -- in lock step, free-running, and with 16-byte
 * SSE stores aligned and not -- LOCKed counters, a CMPXCHG spinlock. */
typedef unsigned long size_t;
int printf(const char *, ...);
int pthread_create(unsigned long *, const void *, void *(*)(void *), void *);
int pthread_join(unsigned long, void **);

#define N 4
#define ROUNDS 200000
static volatile long data[64], flag;
static volatile long ack;
static long bad;
static void *producer(void *a)
{
    (void)a;
    for (long i = 1; i <= ROUNDS; ++i) {
        data[i & 63] = i * 3;
        data[(i + 1) & 63] = i * 5;
        flag = i;                       /* plain store after the data */
        while (ack != i) { }            /* wait for the consumer */
    }
    return 0;
}
static void *consumer(void *a)
{
    (void)a;
    for (long i = 1; i <= ROUNDS; ++i) {
        while (flag != i) { }
        if (data[i & 63] != i * 3 || data[(i + 1) & 63] != i * 5) bad++;
        ack = i;
    }
    return 0;
}
/* free-running: d0, d1, flag stored in that order, read back as flag, d1,
 * d0: a reader must never see d1 < flag or d0 < d1 */
#define FREE 20000000L
static volatile long d0, d1, flag2, stop2;
static long bad_mp2, bad_ord2, reads2;
static void *free_writer(void *a)
{
    (void)a;
    for (long i = 1; i <= FREE; ++i) {
        d0 = i;
        d1 = i;
        flag2 = i;
    }
    stop2 = 1;
    return 0;
}
static void *free_reader(void *a)
{
    (void)a;
    while (!stop2) {
        long f = flag2, x = d1, y = d0;
        if (x < f) bad_mp2++;
        if (y < x) bad_ord2++;
        reads2++;
    }
    return 0;
}
/* the same with the data in two 16-byte MOVDQU stores, one aligned and one
 * not (the translator turns those into two halves) */
#define SSE_ROUNDS 10000000L
static volatile long flag3, stop3;
static unsigned char sbuf[64] __attribute__((aligned(64)));
static long bad_a3, bad_u3, reads3;
static void *sse_writer(void *a)
{
    (void)a;
    for (long i = 1; i <= SSE_ROUNDS; ++i) {
        __asm__ volatile("movq %0, %%xmm0\n\tpunpcklqdq %%xmm0, %%xmm0\n\t"
                         "movdqu %%xmm0, (%1)\n\tmovdqu %%xmm0, 17(%1)"
                         :: "r"(i), "r"(sbuf) : "xmm0", "memory");
        flag3 = i;
    }
    stop3 = 1;
    return 0;
}
static void *sse_reader(void *a)
{
    (void)a;
    while (!stop3) {
        long f = flag3, lo, hi, ulo, uhi;
        __asm__ volatile("movdqu (%4), %%xmm1\n\tmovq %%xmm1, %0\n\tpsrldq $8, %%xmm1\n\t"
                         "movq %%xmm1, %1\n\tmovdqu 17(%4), %%xmm1\n\tmovq %%xmm1, %2\n\t"
                         "psrldq $8, %%xmm1\n\tmovq %%xmm1, %3"
                         : "=r"(lo), "=r"(hi), "=r"(ulo), "=r"(uhi) : "r"(sbuf) : "xmm1", "memory");
        if (lo < f || hi < f) bad_a3++;
        if (ulo < f || uhi < f) bad_u3++;
        reads3++;
    }
    return 0;
}
static long counter, plain, lockword;
static void *adder(void *a)
{
    (void)a;
    for (int i = 0; i < 100000; ++i) {
        __asm__ volatile("lock addq $1, %0" : "+m"(counter) :: "cc");
        long v = 1;
        __asm__ volatile("lock xaddq %0, %1" : "+r"(v), "+m"(counter) :: "cc");
        /* spinlock: cmpxchg 0 -> 1 */
        for (;;) {
            long expect = 0, one = 1;
            unsigned char ok;
            __asm__ volatile("lock cmpxchgq %3, %1\n\tsete %0" : "=q"(ok), "+m"(lockword), "+a"(expect) : "r"(one) : "cc");
            if (ok) break;
            __asm__ volatile("pause");
        }
        plain++;
        __asm__ volatile("" ::: "memory");
        lockword = 0;                   /* release: a plain store on x86 */
    }
    return 0;
}
int main(void)
{
    unsigned long t[N];
    pthread_create(&t[0], 0, producer, 0);
    pthread_create(&t[1], 0, consumer, 0);
    pthread_join(t[0], 0); pthread_join(t[1], 0);
    printf("mp: rounds=%d bad=%ld\n", ROUNDS, bad);
    pthread_create(&t[1], 0, free_reader, 0);
    pthread_create(&t[0], 0, free_writer, 0);
    pthread_join(t[0], 0); pthread_join(t[1], 0);
    printf("mp-free: reads=%ld bad_mp=%ld bad_order=%ld\n", reads2, bad_mp2, bad_ord2);
    pthread_create(&t[1], 0, sse_reader, 0);
    pthread_create(&t[0], 0, sse_writer, 0);
    pthread_join(t[0], 0); pthread_join(t[1], 0);
    printf("mp-sse: reads=%ld bad_aligned=%ld bad_unaligned=%ld\n", reads3, bad_a3, bad_u3);
    for (int i = 0; i < N; ++i) pthread_create(&t[i], 0, adder, 0);
    for (int i = 0; i < N; ++i) pthread_join(t[i], 0);
    printf("locked: counter=%ld plain=%ld (want %d %d)\n", counter, plain, N * 200000, N * 100000);
    return 0;
}

#ifndef __APPLE__
/* glibc entry (no crt1.o in a freestanding build) */
__asm__(".globl _start\n_start:\n\txorl %ebp, %ebp\n\tmovq %rdx, %r9\n\tpopq %rsi\n\tmovq %rsp, %rdx\n\tandq $-16, %rsp\n\tpushq %rax\n\tpushq %rsp\n\txorl %r8d, %r8d\n\txorl %ecx, %ecx\n\tleaq main(%rip), %rdi\n\tcall *__libc_start_main@GOTPCREL(%rip)\n\thlt\n");
#endif
