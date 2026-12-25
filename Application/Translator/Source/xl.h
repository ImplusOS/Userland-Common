#pragma once

#include <stdint.h>
#include <stddef.h>
#include <stdbool.h>
#include <stdarg.h>

#define XL_NORETURN   __attribute__((noreturn))
#define XL_UNUSED     __attribute__((unused))
#define XL_LIKELY(x)   __builtin_expect(!!(x), 1)
#define XL_UNLIKELY(x) __builtin_expect(!!(x), 0)
#define XL_ARRAY_LEN(a) (sizeof(a) / sizeof((a)[0]))

#define XL_PAGE_SIZE 4096ULL
#define XL_PAGE_DOWN(x) ((uint64_t)(x) & ~(XL_PAGE_SIZE - 1ULL))
#define XL_PAGE_UP(x)   (((uint64_t)(x) + XL_PAGE_SIZE - 1ULL) & ~(XL_PAGE_SIZE - 1ULL))

void *memcpy(void *dst, const void *src, size_t n);
void *memmove(void *dst, const void *src, size_t n);
void *memset(void *dst, int c, size_t n);
int memcmp(const void *a, const void *b, size_t n);
size_t strlen(const char *s);
int strcmp(const char *a, const char *b);
int strncmp(const char *a, const char *b, size_t n);
char *strrchr(const char *s, int c);

int xl_vsnprintf(char *buf, size_t size, const char *fmt, va_list ap);
int xl_snprintf(char *buf, size_t size, const char *fmt, ...)
    __attribute__((format(printf, 3, 4)));

void xl_log(const char *fmt, ...) __attribute__((format(printf, 1, 2)));
XL_NORETURN void xl_fatal(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

extern int g_xl_debug;
extern int g_xl_strace;

extern int g_xl_trace_mmap;

extern int g_xl_keep_wine_top_area;

extern uint64_t g_xl_strace_only[8];
#define XL_DEBUG(...) do { if (XL_UNLIKELY(g_xl_debug)) xl_log(__VA_ARGS__); } while (0)

void *xl_map(size_t size);
void xl_unmap(void *p, size_t size);

typedef struct { volatile uint32_t v; } xl_lock_t;
void xl_lock(xl_lock_t *l);
void xl_unlock(xl_lock_t *l);

#define XL_NSIG 64

typedef struct {
    int32_t si_signo;
    int32_t si_errno;
    int32_t si_code;
    int32_t __pad;
    union {
        uint64_t addr;
        struct { int32_t pid; uint32_t uid; } kill;
        uint8_t raw[112];
    } u;
} xl_siginfo_t;
_Static_assert(sizeof(xl_siginfo_t) == 128, "siginfo_t");

typedef struct {
    uint64_t handler;
    uint64_t flags;
    uint64_t restorer;
    uint64_t mask;
} xl_ksigaction_t;

#define XL_SIG_DFL 0ULL
#define XL_SIG_IGN 1ULL

#define XL_SA_NOCLDSTOP 0x00000001ULL
#define XL_SA_NOCLDWAIT 0x00000002ULL
#define XL_SA_SIGINFO   0x00000004ULL
#define XL_SA_RESTORER  0x04000000ULL
#define XL_SA_ONSTACK   0x08000000ULL
#define XL_SA_RESTART   0x10000000ULL
#define XL_SA_NODEFER   0x40000000ULL
#define XL_SA_RESETHAND 0x80000000ULL

#define XL_SS_ONSTACK 1
#define XL_SS_DISABLE 2

#define XL_SIGHUP  1
#define XL_SIGINT  2
#define XL_SIGQUIT 3
#define XL_SIGILL  4
#define XL_SIGTRAP 5
#define XL_SIGABRT 6
#define XL_SIGBUS  7
#define XL_SIGFPE  8
#define XL_SIGKILL 9
#define XL_SIGUSR1 10
#define XL_SIGSEGV 11
#define XL_SIGUSR2 12
#define XL_SIGPIPE 13
#define XL_SIGALRM 14
#define XL_SIGTERM 15
#define XL_SIGCHLD 17
#define XL_SIGCONT 18
#define XL_SIGSTOP 19
#define XL_SIGTSTP 20
#define XL_SIGTTIN 21
#define XL_SIGTTOU 22
#define XL_SIGURG  23
#define XL_SIGWINCH 28
#define XL_SIGSYS  31

#define XL_SIGBIT(s) (1ULL << ((s) - 1))

#define XL_SYNC_SIGS (XL_SIGBIT(XL_SIGSEGV) | XL_SIGBIT(XL_SIGBUS) | \
                      XL_SIGBIT(XL_SIGILL) | XL_SIGBIT(XL_SIGFPE) | \
                      XL_SIGBIT(XL_SIGTRAP))

#define XL_SI_USER     0
#define XL_SI_KERNEL   0x80
#define XL_ILL_ILLOPC  1
#define XL_ILL_ILLOPN  2
#define XL_ILL_PRVOPC  5
#define XL_FPE_INTDIV  1
#define XL_FPE_INTOVF  2
#define XL_SEGV_MAPERR 1
#define XL_SEGV_ACCERR 2
#define XL_BUS_ADRALN  1
#define XL_TRAP_BRKPT  1

#define XL_EPERM   1
#define XL_ENOENT  2
#define XL_ESRCH   3
#define XL_EINTR   4
#define XL_EIO     5
#define XL_ENOEXEC 8
#define XL_EBADF   9
#define XL_EAGAIN  11
#define XL_ENOMEM  12
#define XL_EFAULT  14
#define XL_EEXIST  17
#define XL_EINVAL  22
#define XL_ENOTTY  25
#define XL_ERANGE  34
#define XL_ENAMETOOLONG 36
#define XL_ENOSYS  38
#define XL_ELOOP   40

typedef struct { uint64_t r[24]; } xl_jmpbuf_t;

#define XL_SYS_HIST 512u

typedef struct gthread {
    struct gthread *self;

    volatile uint32_t sig_pending_flag;
    uint32_t wow_faults;
    int32_t tid;
    volatile uint64_t sig_pending;
    uint64_t guest_mask;
    uint64_t suspend_mask;
    int32_t suspend_active;
    int32_t _pad0;
    uint64_t ss_sp;
    uint64_t ss_size;
    int32_t ss_flags;

    int32_t fault_sig;
    int32_t fault_code;
    int32_t in_frame_setup;
    uint64_t fault_addr;
    uint64_t fault_host_pc;
    xl_jmpbuf_t jb;
    void *mapping;
    size_t mapping_size;
    uint64_t host_stack_top;
    struct gthread *next_free;

    void *engine;

    void *engine32;

    struct gthread *all_next;

    uint64_t nsyscalls;
    uint64_t dump_prev_syscalls;

    uint32_t sys_hist[XL_SYS_HIST];

    uint32_t samp_32, samp_64, samp_sys;
    volatile uint32_t in_syscall;
    volatile uint32_t cur_nr;
    uint32_t samp_nr[XL_SYS_HIST];
    xl_siginfo_t sig_info[XL_NSIG + 1];

    _Alignas(64) uint8_t cpu[];
} gthread_t;

_Static_assert(__builtin_offsetof(gthread_t, sig_pending_flag) == 8,
               "host_safe_syscall reads sig_pending_flag at offset 8");

gthread_t *xl_current(void);

gthread_t *xl_thread_alloc(void);
void xl_thread_free(gthread_t *t);
XL_NORETURN void xl_thread_loop(gthread_t *t);

enum {
    XL_EV_NONE = 0,
    XL_EV_SYSCALL,
    XL_EV_SIGNAL,
    XL_EV_FAULT,
};

#define XL_ERESTART     (-512L)
#define XL_EJUSTRETURN  (-514L)

long xl_syscall(gthread_t *t, long nr, uint64_t a[6]);

long xl_host_syscall(gthread_t *t, long nr, uint64_t a[6]);

long xl_host_syscall_plain(long nr, uint64_t a[6]);
const char *xl_syscall_name(long nr);

extern char g_xl_exe_path[512];

extern uint64_t g_xl_guest_stack_lo, g_xl_guest_stack_hi;

extern char g_xl_self_path[512];

extern char **g_xl_envp;

extern uint64_t g_xl_host_hwcap;
#define XL_HWCAP_A64_AES   (1ULL << 3)
#define XL_HWCAP_A64_PMULL (1ULL << 4)
#define XL_HWCAP_A64_LRCPC  (1ULL << 15)
#define XL_HWCAP_A64_ILRCPC (1ULL << 26)

extern uint64_t g_xl_prog_base;
extern uint64_t g_xl_prog_phdr, g_xl_prog_phnum;

extern volatile uint64_t g_xl_code_epoch;
void xl_code_map_update(uint64_t addr, uint64_t len, int prot);
bool xl_code_is_readonly(uint64_t start, uint64_t end);

extern volatile uint64_t g_xl_inval_seq;
bool xl_code_inval_since(uint64_t *seen, void (*fn)(uint64_t start, uint64_t end, void *arg),
                         void *arg);

void xl_signal_init(void);
long xl_sys_rt_sigaction(gthread_t *t, int sig, uint64_t act, uint64_t oact,
                         uint64_t sigsetsize);
long xl_sys_rt_sigprocmask(gthread_t *t, int how, uint64_t set, uint64_t oset,
                           uint64_t sigsetsize);
long xl_sys_sigaltstack(gthread_t *t, uint64_t ss, uint64_t oss);
long xl_sys_rt_sigsuspend(gthread_t *t, uint64_t mask, uint64_t sigsetsize);

void xl_signal_deliver(gthread_t *t);

void xl_signal_raise_sync(gthread_t *t, int sig, int code, uint64_t addr);

bool xl_signal_should_restart(gthread_t *t);

void xl_signal_sync_host_mask(gthread_t *t);

bool xl_signal_on_altstack(gthread_t *t, uint64_t sp);
uint64_t xl_signal_frame_top(gthread_t *t, int sig, uint64_t flags, uint64_t sp);
void xl_signal_get_action(int sig, xl_ksigaction_t *out);

void xl_signal_set_guest_mask(gthread_t *t, uint64_t mask);

void xl_signal_before_exec(void);

void xl_signal_after_fork_child(gthread_t *t);

XL_NORETURN void xl_signal_die(int sig);

long xl_sys_clone(gthread_t *t, uint64_t flags, uint64_t newsp, uint64_t ptid,
                  uint64_t ctid, uint64_t tls);
XL_NORETURN void xl_thread_exit(gthread_t *t, int code);
bool xl_is_multithreaded(void);

extern volatile int g_xl_mt;

void xl_host_signal(int sig, xl_siginfo_t *info, void *uc);
XL_NORETURN void xl_fault_resume(gthread_t *t);

typedef struct {
    const char *name;
    uint16_t elf_machine;
    const char *platform;
    uint64_t hwcap;
    uint64_t hwcap2;
    uint64_t minsigstksz;
    size_t cpu_size;
    const char *lib_path;
} xl_guest_desc_t;

extern const xl_guest_desc_t g_xl_guest;

void guest_cpu_init(gthread_t *t, uint64_t pc, uint64_t sp);
int  guest_run(gthread_t *t);
void guest_syscall(gthread_t *t);
uint64_t guest_pc(gthread_t *t);
uint64_t guest_sp(gthread_t *t);

uint64_t guest_syscall_nr(gthread_t *t);

uint64_t guest_sample_pc(gthread_t *t, int *mode32);
void guest_dump(gthread_t *t);

void guest_dump_thread(gthread_t *t);

void xl_dump_start(unsigned seconds);
void xl_dump_set_sampling(int on);

bool xl_dump_active(void);

void guest_fault_note(gthread_t *t);

extern int g_xl_fault_log;

extern int g_xl_jit_debug_ok;

void guest_clone_child(gthread_t *child, uint64_t sp, bool set_tls, uint64_t tls);

void guest_fork_locks(int acquire);
void xl_code_fork_locks(int acquire);
void xl_signal_fork_locks(int acquire);

bool guest_signal_setup(gthread_t *t, int sig, const xl_siginfo_t *info,
                        const xl_ksigaction_t *act, uint64_t saved_mask);
long guest_rt_sigreturn(gthread_t *t);

long guest_arch_syscall(gthread_t *t, long nr, uint64_t a[6]);

void guest_fix_uname(void *utsname);

void guest_thread_enter(gthread_t *t);

bool guest_jit_fault(gthread_t *t, void *uc);

bool guest_jit_align_fault(gthread_t *t, uint64_t host_pc);
