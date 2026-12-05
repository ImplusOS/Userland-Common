/*
 * Guest threads.
 *
 * Every guest thread is a host thread of the translator. Its gthread_t and
 * the host stack the translator runs it on share one mapping:
 *
 *     [guard page][host stack ............][gthread_t + guest CPU]
 *
 * and the host thread pointer points at the gthread_t, so the host signal
 * handler and the run loop find it without a lookup.
 *
 * clone() of a thread (CLONE_VM) becomes a host clone() onto a fresh
 * mapping whose guest CPU is a copy of the caller's; anything without
 * CLONE_VM (fork) is a host fork, after which the child's copy of the
 * caller's gthread_t simply carries on. vfork (CLONE_VM | CLONE_VFORK
 * without CLONE_THREAD) is run as a fork: the child cannot share the
 * parent's host stack.
 */

#include "xl.h"
#include "host.h"

#define HOST_STACK_SIZE (512u * 1024u)

#define CLONE_VM        0x00000100ULL
#define CLONE_VFORK     0x00004000ULL
#define CLONE_THREAD    0x00010000ULL
#define CLONE_SETTLS    0x00080000ULL

static xl_lock_t g_free_lock;
static gthread_t *g_free_threads;
static gthread_t *g_all_threads;
volatile int g_xl_mt;

gthread_t *xl_current(void)
{
    return xl_host_tp();
}

static bool thread_is_gone(int32_t tid)
{
    return host_tgkill(host_getpid(), tid, 0) == -XL_ESRCH;
}

gthread_t *xl_thread_alloc(void)
{
    gthread_t *t = NULL;
    xl_lock(&g_free_lock);
    for (gthread_t **pp = &g_free_threads; *pp != NULL; pp = &(*pp)->next_free) {
        if (thread_is_gone((*pp)->tid)) {
            t = *pp;
            *pp = t->next_free;
            break;
        }
    }
    xl_unlock(&g_free_lock);

    if (t == NULL) {
        size_t head = XL_PAGE_UP(sizeof(gthread_t) + g_xl_guest.cpu_size);
        size_t size = XL_PAGE_SIZE + HOST_STACK_SIZE + head;
        uint8_t *m = xl_map(size);
        if (m == NULL) {
            return NULL;
        }
        (void)host_mprotect((uint64_t)(uintptr_t)m, XL_PAGE_SIZE, 0);
        t = (gthread_t *)(void *)(m + XL_PAGE_SIZE + HOST_STACK_SIZE);
        t->mapping = m;
        t->mapping_size = size;
        t->host_stack_top = (uint64_t)(uintptr_t)t;
        xl_lock(&g_free_lock);
        t->all_next = g_all_threads;
        g_all_threads = t;
        xl_unlock(&g_free_lock);
    }
    void *mapping = t->mapping;
    size_t mapping_size = t->mapping_size;
    uint64_t top = t->host_stack_top;
    void *engine = t->engine;
    void *engine32 = t->engine32;
    gthread_t *all_next = t->all_next;
    memset(t, 0, sizeof(gthread_t) + g_xl_guest.cpu_size);
    t->self = t;
    t->mapping = mapping;
    t->mapping_size = mapping_size;
    t->host_stack_top = top;
    t->engine = engine;
    t->engine32 = engine32;
    t->all_next = all_next;
    t->ss_flags = XL_SS_DISABLE;
    return t;
}

void xl_thread_free(gthread_t *t)
{
    xl_lock(&g_free_lock);
    t->next_free = g_free_threads;
    g_free_threads = t;
    xl_unlock(&g_free_lock);
}

XL_NORETURN void xl_fault_resume(gthread_t *t)
{
    host_longjmp(&t->jb, XL_EV_FAULT);
}

XL_NORETURN void xl_thread_loop(gthread_t *self)
{
    guest_thread_enter(self);
    for (;;) {
        /* Re-read after a longjmp lands here: nothing local survives it. */
        int ev = host_setjmp(&xl_current()->jb);
        gthread_t *t = xl_current();
        if (ev == 0) {
            ev = guest_run(t);
        }
        switch (ev) {
        case XL_EV_SYSCALL: {
            ++t->nsyscalls;
            const uint64_t nr = guest_syscall_nr(t);
            ++t->sys_hist[nr < XL_SYS_HIST ? nr : XL_SYS_HIST - 1u];
            t->cur_nr = (uint32_t)(nr < XL_SYS_HIST ? nr : XL_SYS_HIST - 1u);
            t->in_syscall = 1;
            guest_syscall(t);
            t->in_syscall = 0;
            break;
        }
        case XL_EV_FAULT:
            if (t->fault_sig == 0) {
                break;          /* recovered (guest_jit_align_fault) */
            }
            if (t->in_frame_setup) {
                /* The handler's frame could not be written: Linux kills
                 * the process with SIGSEGV. */
                xl_log("cannot write a signal frame at sp %lx", guest_sp(t));
                xl_signal_die(XL_SIGSEGV);
            } else {
                guest_fault_note(t);
                xl_signal_raise_sync(t, t->fault_sig, t->fault_code, t->fault_addr);
            }
            break;
        default:
            break;
        }
        xl_signal_deliver(t);
    }
}

static void thread_start(void *arg)
{
    gthread_t *t = arg;
    t->tid = (int32_t)host_gettid();
    xl_thread_loop(t);
}

/* XL_DUMP=<seconds>: a host thread of the translator's own that wakes every
 * <seconds> and logs the state of each live guest thread -- where a stalled
 * program is waiting, without a debugger. It runs no guest code and blocks
 * every signal, so the guest's signals keep going to the guest's threads.
 * Its record is marked tid -1 so the walk skips it and nothing recycles
 * it. Reading another thread's CPU state while it runs is racy; a thread
 * blocked in a system call -- the interesting case -- holds still. */
static unsigned g_dump_period;
static int g_dump_sample;
static void xl_dump_spawn(unsigned seconds);

/* XL_DUMP_SAMPLE=1: between rounds the watcher looks at every thread each
 * millisecond -- in 32-bit code, in a system call (the host call it is
 * blocked in or making), or elsewhere in 64-bit code -- and counts the 4 KiB
 * code pages it finds busy threads in. The PC is the one the translator last
 * wrote back (block exits, helpers, system calls), so a page is a coarse
 * "around here". */
#define SAMP_PAGES 64u
static struct { uint64_t page; uint32_t n; uint8_t m32; } g_samp[SAMP_PAGES];

static void samp_note(uint64_t pc, int m32)
{
    const uint64_t page = pc & ~0xFFFull;
    unsigned free_slot = SAMP_PAGES;
    for (unsigned k = 0; k < SAMP_PAGES; ++k) {
        if (g_samp[k].n != 0u && g_samp[k].page == page) {
            ++g_samp[k].n;
            return;
        }
        if (g_samp[k].n == 0u && free_slot == SAMP_PAGES) free_slot = k;
    }
    if (free_slot < SAMP_PAGES) {
        g_samp[free_slot].page = page;
        g_samp[free_slot].n = 1u;
        g_samp[free_slot].m32 = (uint8_t)m32;
    }
}

static void samp_take(gthread_t *self)
{
    for (gthread_t *t = g_all_threads; t != NULL; t = t->all_next) {
        if (t == self || t->tid <= 0) continue;
        int m32 = 0;
        const uint64_t pc = guest_sample_pc(t, &m32);
        if (t->in_syscall) {
            ++t->samp_sys;
            ++t->samp_nr[t->cur_nr < XL_SYS_HIST ? t->cur_nr : 0u];
        } else if (m32) {
            ++t->samp_32;
            samp_note(pc, 1);
        } else {
            ++t->samp_64;
            samp_note(pc, 0);
        }
    }
}

static void dump_loop(void *arg)
{
    gthread_t *self = arg;
    const uint64_t all = ~0ULL;
    (void)host_rt_sigprocmask(2 /* SIG_SETMASK */, &all, NULL);
    xl_log("[dump] watching pid %ld every %u s: %s (base %lx)", host_getpid(), g_dump_period,
           g_xl_exe_path, g_xl_prog_base);
    for (unsigned round = 1;; ++round) {
        if (g_dump_sample) {
            const struct { int64_t sec, nsec; } ms = { 0, 1000000 };
            for (unsigned k = 0; k < g_dump_period * 1000u; ++k) {
                (void)host_nanosleep(&ms);
                samp_take(self);
            }
        } else {
            struct { int64_t sec, nsec; } ts = { (int64_t)g_dump_period, 0 };
            (void)host_nanosleep(&ts);
        }
        xl_log("[dump] ---- round %u (pid %ld) ----", round, host_getpid());
        if (g_dump_sample) {
            for (int k = 0; k < 12; ++k) {
                unsigned best = SAMP_PAGES;
                for (unsigned j = 0; j < SAMP_PAGES; ++j) {
                    if (g_samp[j].n != 0u && (best == SAMP_PAGES || g_samp[j].n > g_samp[best].n)) best = j;
                }
                if (best == SAMP_PAGES) break;
                xl_log("[dump]   hot page %lx (%s): %u", g_samp[best].page,
                       g_samp[best].m32 ? "32-bit" : "64-bit", g_samp[best].n);
                g_samp[best].n = 0;
            }
            memset(g_samp, 0, sizeof(g_samp));
        }
#ifdef XL_PROFILE
        {
            extern void guest_prof_round(void) __attribute__((weak));
            if (guest_prof_round != NULL) guest_prof_round();
        }
#endif
        for (gthread_t *t = g_all_threads; t != NULL; t = t->all_next) {
            if (t == self || t->tid <= 0 || thread_is_gone(t->tid)) continue;
            const uint64_t n = t->nsyscalls;
            char top[160];
            size_t tl = 0;
            top[0] = '\0';
            for (int k = 0; k < 6; ++k) {
                unsigned best = 0;
                for (unsigned j = 1; j < XL_SYS_HIST; ++j) {
                    if (t->sys_hist[j] > t->sys_hist[best]) best = j;
                }
                if (t->sys_hist[best] == 0u) break;
                tl += (size_t)xl_snprintf(top + tl, sizeof(top) - tl, " %u:%u", best,
                                          t->sys_hist[best]);
                t->sys_hist[best] = 0;
                if (tl >= sizeof(top) - 24u) break;
            }
            memset(t->sys_hist, 0, sizeof(t->sys_hist));
            xl_log("[dump] tid %d: %lu system calls since the last round (nr:count%s)", t->tid,
                   n - t->dump_prev_syscalls, top);
            if (g_dump_sample) {
                char where[160];
                size_t wl = 0;
                where[0] = '\0';
                for (int k = 0; k < 6; ++k) {
                    unsigned best = 0;
                    for (unsigned j = 1; j < XL_SYS_HIST; ++j) {
                        if (t->samp_nr[j] > t->samp_nr[best]) best = j;
                    }
                    if (t->samp_nr[best] == 0u) break;
                    wl += (size_t)xl_snprintf(where + wl, sizeof(where) - wl, " %u:%u", best,
                                              t->samp_nr[best]);
                    t->samp_nr[best] = 0;
                    if (wl >= sizeof(where) - 24u) break;
                }
                memset(t->samp_nr, 0, sizeof(t->samp_nr));
                xl_log("[dump] tid %d: samples 32-bit %u, 64-bit %u, in a system call %u (nr:samples%s)",
                       t->tid, t->samp_32, t->samp_64, t->samp_sys, where);
                t->samp_32 = t->samp_64 = t->samp_sys = 0;
            }
            t->dump_prev_syscalls = n;
            guest_dump_thread(t);
        }
    }
}

bool xl_dump_active(void)
{
    return g_dump_period != 0u;
}

void xl_dump_set_sampling(int on)
{
    g_dump_sample = on;
}

void xl_dump_start(unsigned seconds)
{
    if (seconds == 0u || g_dump_period != 0u) return;
    xl_dump_spawn(seconds);
}

/* The watcher thread itself: once per process image, and again in a fork
 * child, which keeps only the thread that forked (a daemon such as
 * wineserver lives in one). */
static void xl_dump_spawn(unsigned seconds)
{
    gthread_t *w = xl_thread_alloc();
    if (w == NULL) return;
    w->tid = -1;
    g_dump_period = seconds;
    /* CLONE_VM | CLONE_FS | CLONE_FILES | CLONE_SIGHAND | CLONE_THREAD |
     * CLONE_SYSVSEM, with the record as the thread pointer. */
    const long r = host_clone(0x00050f00ULL | CLONE_SETTLS, w->host_stack_top, 0, 0,
                              (uint64_t)(uintptr_t)w, dump_loop, w);
    if (r < 0) {
        xl_log("[dump] cannot start the dump thread (%ld)", r);
    }
}

bool xl_is_multithreaded(void);
bool xl_is_multithreaded(void)
{
    return g_xl_mt != 0;
}

long xl_sys_clone(gthread_t *t, uint64_t flags, uint64_t newsp, uint64_t ptid,
                  uint64_t ctid, uint64_t tls);
long xl_sys_clone(gthread_t *t, uint64_t flags, uint64_t newsp, uint64_t ptid,
                  uint64_t ctid, uint64_t tls)
{
    const bool settls = (flags & CLONE_SETTLS) != 0u;

    if ((flags & CLONE_VM) != 0u &&
        !((flags & CLONE_VFORK) != 0u && (flags & CLONE_THREAD) == 0u)) {
        gthread_t *c = xl_thread_alloc();
        if (c == NULL) {
            return -XL_EAGAIN;
        }
        memcpy(c->cpu, t->cpu, g_xl_guest.cpu_size);
        c->guest_mask = t->guest_mask;
        guest_clone_child(c, newsp, settls, tls);
        g_xl_mt = 1;
        long r = host_clone(flags | CLONE_SETTLS, c->host_stack_top, ptid, ctid,
                            (uint64_t)(uintptr_t)c, thread_start, c);
        if (r < 0) {
            c->tid = 0;
            xl_thread_free(c);
        }
        return r;
    }

    /* fork, or vfork run as one.
     *
     * Only the calling thread exists in the child, so a translator lock that
     * another thread holds at the moment of the fork would stay held there
     * forever, and the child would spin on it at its first mmap or signal
     * (the code-range lock is taken on every mapping change). Take every
     * lock first, the way pthread_atfork handlers do, and let go of them on
     * both sides once the fork is done -- the child then also inherits the
     * tables they protect in a consistent state. */
    xl_signal_fork_locks(1);
    xl_code_fork_locks(1);
    guest_fork_locks(1);
    xl_lock(&g_free_lock);
    uint64_t hflags = flags & ~(CLONE_SETTLS | CLONE_VM | CLONE_VFORK);
    uint64_t a[6] = { hflags, 0, ptid, ctid, 0, 0 };
    long r = xl_host_syscall_plain(56 /* clone */, a);
    if (r == 0) {
        t->tid = (int32_t)host_gettid();
        /* Only this thread exists in the child. */
        g_free_threads = NULL;
    }
    xl_unlock(&g_free_lock);
    guest_fork_locks(0);
    xl_code_fork_locks(0);
    xl_signal_fork_locks(0);
    if (r == 0) {
        guest_clone_child(t, newsp, settls, tls);
        xl_signal_after_fork_child(t);
        if (g_dump_period != 0u) {
            xl_dump_spawn(g_dump_period);
        }
    }
    return r;
}

XL_NORETURN void xl_thread_exit(gthread_t *t, int code);
XL_NORETURN void xl_thread_exit(gthread_t *t, int code)
{
    xl_thread_free(t);
    host_exit_thread(code);
}
