typedef unsigned long size_t;
typedef unsigned long u64;
int printf(const char *, ...);
void *mmap(void *, size_t, int, int, int, long);
int munmap(void *, size_t);
int mprotect(void *, size_t, int);
int sigaction(int, const void *, void *);
int setitimer(int, const void *, void *);
void *memcpy(void *, const void *, size_t);
struct ksa { void (*h)(int, void *, void *); unsigned long mask[16]; int flags; void (*restorer)(void); };

static void put_fn(unsigned char *p, unsigned v)
{
    p[0] = 0xB8; memcpy(p + 1, &v, 4); p[5] = 0xC3;
}

static volatile int alarmed;
static void on_alarm(int s, void *i, void *u) { (void)s; (void)i; (void)u; alarmed = 1; }

static u64 seen_rax, seen_rip, seen_fl, seen_rbx;
static u64 good_cell;
static void on_segv(int s, void *info, void *uc)
{
    (void)s; (void)info;
    u64 *gregs = (u64 *)((char *)uc + 40);
    seen_rax = gregs[13]; seen_rbx = gregs[11]; seen_rip = gregs[16]; seen_fl = gregs[17];
    gregs[14] = (u64)&good_cell;
}

int main(void)
{

    unsigned char *code = mmap(0, 4096, 7, 0x22, -1, 0);
    int (*fn)(void) = (int (*)(void))code;
    long sum = 0;
    for (int i = 0; i < 1000; ++i) {
        put_fn(code, (unsigned)i);
        sum += fn();
        sum += fn();
    }
    printf("smc rwx: %ld (want %ld)\n", sum, 999L * 1000L);

    unsigned char *c2 = mmap(0, 4096, 3, 0x22, -1, 0);
    int (*fn2)(void) = (int (*)(void))c2;
    sum = 0;
    for (int i = 0; i < 200; ++i) {
        mprotect(c2, 4096, 3);
        put_fn(c2, (unsigned)(i * 3));
        mprotect(c2, 4096, 5);
        sum += fn2() + fn2();
    }
    printf("smc mprotect: %ld (want %ld)\n", sum, 2L * 3L * 199L * 200L / 2L);

    unsigned char *c3 = mmap(0, 4096, 3, 0x22, -1, 0);
    put_fn(c3, 11); mprotect(c3, 4096, 5);
    int a = ((int (*)(void))c3)();
    munmap(c3, 4096);
    unsigned char *c4 = mmap(c3, 4096, 3, 0x32  , -1, 0);
    put_fn(c4, 22); mprotect(c4, 4096, 5);
    int b = ((int (*)(void))c4)();
    printf("remap: %d %d same=%d\n", a, b, c3 == c4);

    struct ksa sa = { 0 };
    sa.h = on_alarm; sa.flags = 4;
    sigaction(14, &sa, 0);
    long it[4] = { 0, 0, 0, 20000 };
    setitimer(0, it, 0);
    u64 spins = 0;
    while (!alarmed) spins++;
    printf("alarm: stopped=%d spun=%s\n", alarmed, spins > 1000 ? "yes" : "no");

    struct ksa sb = { 0 };
    sb.h = on_segv; sb.flags = 4;
    sigaction(11, &sb, 0);
    u64 rax_out, fl_out; unsigned char lt, z;
    __asm__ volatile(
        "movq $8, %%rcx\n\t"
        "movq $40, %%rax\n\t"
        "movq $3, %%rbx\n\t"
        "addq %%rbx, %%rax\n\t"
        "cmpq $50, %%rax\n\t"
        "movq %%rax, (%%rcx)\n\t"
        "setl %2\n\t"
        "setz %3\n\t"
        "pushfq\n\tpopq %1\n\t"
        : "=a"(rax_out), "=r"(fl_out), "=r"(lt), "=r"(z) : : "rbx", "rcx", "memory", "cc");
    printf("fault: handler rax=%lu rbx=%lu flags=%03lx rip_ok=%d | after: cell=%lu lt=%d z=%d flags=%03lx\n",
           seen_rax, seen_rbx, seen_fl & 0x8d5, seen_rip != 0, good_cell, lt, z, fl_out & 0x8d5);

    unsigned char *c5 = mmap(0, 4096, 7, 0x22, -1, 0);
    static const unsigned char jmp_r10[] = {
        0x49, 0xBA, 0, 0, 0, 0, 0, 0, 0, 0,
        0x48, 0x41, 0xFF, 0xE2,
        0x0F, 0x0B };
    static const unsigned char rex_66[] = {
        0xB8, 0x11, 0x11, 0x11, 0x11,
        0x48, 0x66, 0xB8, 0x34, 0x12,
        0xC3 };
    static const unsigned char rex_rex[] = {
        0x48, 0x40, 0xB8, 0x78, 0x56, 0x34, 0x12,
        0xC3 };
    u64 target = (u64)(c5 + 64);
    memcpy(c5, jmp_r10, sizeof(jmp_r10));
    memcpy(c5 + 2, &target, 8);
    put_fn(c5 + 64, 77);
    memcpy(c5 + 128, rex_66, sizeof(rex_66));
    memcpy(c5 + 192, rex_rex, sizeof(rex_rex));
    printf("rex: jmp=%d ax=%x imm=%x (want 77 11111234 12345678)\n", ((int (*)(void))c5)(),
           ((int (*)(void))(c5 + 128))(), ((int (*)(void))(c5 + 192))());
    return 0;
}

#ifndef __APPLE__

__asm__(".globl _start\n_start:\n\txorl %ebp, %ebp\n\tmovq %rdx, %r9\n\tpopq %rsi\n\tmovq %rsp, %rdx\n\tandq $-16, %rsp\n\tpushq %rax\n\tpushq %rsp\n\txorl %r8d, %r8d\n\txorl %ecx, %ecx\n\tleaq main(%rip), %rdi\n\tcall *__libc_start_main@GOTPCREL(%rip)\n\thlt\n");
#endif
