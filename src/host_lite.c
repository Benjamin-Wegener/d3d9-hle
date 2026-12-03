/*
 * host_lite.c - the portable spine of a win32hle host (see win32hle.h).
 *
 * Owns the recomp32 register file, the machine lock, each thread's simulated
 * TIB (g_fs_base), the dispatch lookups, the shim registry, and the explicit
 * native -> guest call. No inline asm and no OS exception handling: every
 * import is a C shim, so the guest -> native and native -> guest paths are both
 * ordinary C calls. Builds under gcc/clang -m32 and MSVC x86 alike.
 *
 * "lite" because it is the spine without a PE loader: enough to drive lifted
 * code and the shim layer (the selftest does exactly that). A full game host
 * adds image mapping and IAT binding on top; those are separate.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stddef.h>
#include <stdio.h>
#include <stdlib.h>
#include <stdarg.h>
#include <string.h>
#include <pthread.h>
#include <sched.h>
#include <time.h>
#include "win32hle.h"
#include "hle_trace.h"
#include "hle_synctrace.h"

/* hle_synctrace.c owns the trace switch; a small host that links host_lite.c
 * without it gets this weak copy, which stays 0 (trace off). */
__attribute__((weak)) int hle_synctrace_on;
/* The handle trace prints thread ids from kernel32.c; a host that links
 * host_lite.c without kernel32.c traces with id 0. */
__attribute__((weak)) uint32_t hle_thread_id(void) { return 0; }
/* FAIL_RET logs refusals through hle_d3d9_fail_log (d3d9_idirect3ddevice9.c);
 * a host without the device links this silent fallback. */
__attribute__((weak)) void hle_d3d9_fail_log(const char *fn, const char *file, int line, uint32_t code) {
    (void)fn; (void)file; (void)line; (void)code;
}

/* ------------------------------------------------------------ register file
 * recomp_types.h declares these extern; exactly one translation unit defines
 * them, and for a win32hle host that is here. (Mirrors native32.c.)
 *
 * Every guest thread owns its register file; the old global names are now
 * __thread objects, so no register state has to travel with the machine lock.
 * guest_cpu_t is the context view over these very objects and g_guest_cpu is
 * its per-thread pointer; the two never hold separate copies. */
__thread uint32_t g_eax, g_ecx, g_edx, g_esp, g_ebx, g_esi, g_edi, g_ebp;
__thread double   g_st[8];
__thread int      g_fp_top;
__thread uint16_t g_fpu_cw = 0x027F;
__thread uint64_t g_mm[8];
__thread xmm_t    g_xmm[8];
__thread uint32_t g_mxcsr = 0x1F80, g_fs_base, g_gs_base;
__thread guest_cpu_t g_guest_cpu_ctx;
__thread guest_cpu_t *g_guest_cpu;   /* bound to &g_guest_cpu_ctx by mach_enter */
#ifdef RECOMP_X87_RING
/* the x87 stack, a pointer into a long buffer (recomp_types.h fp_push_ring) */
double   g_stbuf[X87_RING], *g_stp = g_stbuf + X87_RING / 2;
int64_t  g_sti64buf[X87_RING], *g_sti64p = g_sti64buf + X87_RING / 2;
void recomp_x87_recentre(void) {
    double v[8];
    int64_t w[8];
    memcpy(v, g_stp, sizeof v), memcpy(w, g_sti64p, sizeof w);
    g_stp = g_stbuf + X87_RING / 2, g_sti64p = g_sti64buf + X87_RING / 2;
    memcpy(g_stp, v, sizeof v), memcpy(g_sti64p, w, sizeof w);
}
#define X87_TOP g_stp                   /* st(0..7), saved and loaded with a thread */
#else
#define X87_TOP g_st
#endif
uint16_t  g_seg_cs, g_seg_ds, g_seg_es, g_seg_fs, g_seg_gs, g_seg_ss;
ptrdiff_t g_mem_base = 0;   /* flat: 0; based: set by hle_mem_init (guest_mem.c) */
uint32_t  g_cur_func;
const char *g_cur_import;
uint32_t  g_icall_trace[ICALL_TRACE_SIZE], g_icall_from[ICALL_TRACE_SIZE];
uint32_t  g_icall_trace_idx, g_icall_count;

int win32hle_trace;

/* Opt-in exit diagnostics: hosts that do not link hle_trace.c get these weak
 * no-ops, so shim_entry stays linkable and the off path costs one branch. */
int hle_exitdiag_on;
__attribute__((weak)) int hle_exitdiag_enter(const char *name, uint32_t esp) {
    (void)name; (void)esp; return -1;
}
__attribute__((weak)) void hle_exitdiag_leave(int slot, uint32_t eax) {
    (void)slot; (void)eax;
}
__attribute__((weak)) void hle_exitdiag_flush(const char *reason, int code) {
    (void)reason; (void)code;
}
__attribute__((weak)) void hle_exitdiag_last_error(uint32_t code) { (void)code; }

void hle_fatal(const char *fmt, ...) {
    va_list ap; va_start(ap, fmt);
    fprintf(stderr, "[win32hle] FATAL: ");
    vfprintf(stderr, fmt, ap);
    fprintf(stderr, "\n");
    va_end(ap);
    /* CRT abort()/_purecall/terminate end up here, not in hle_exit. */
    hle_exitdiag_flush("hle_fatal/abort", 3);
    abort();
}

/* --------------------------------------------------------------- the lock
 * One mutex serialises the (global) register file. A thread holds it while it
 * runs lifted code; mach_enter/mach_leave nest per thread (a shim that calls
 * back into the guest nests the claim) and only the outermost pair takes and
 * gives the mutex, saving and loading the thread's registers as it does.
 *
 * A thread gives the machine to others mid-run only through hle_yield and the
 * hle_block_begin/end pair, which save its registers first. (Unlocking from a
 * nested depth without that is how another thread's registers end up in this
 * one's lifted code.) Every import is a yield point when another thread is
 * waiting (shim_entry), as every native call is under native32, and so is
 * every RECOMP_YIELD_EVERY-th loop back-edge (recomp_yield_hook). */
/* Letting a waiter in: sched_yield gives the CPU up on a real OS; in a
 * browser's worker it returns at once, so the thread took the lock straight
 * back and a timer thread never ran (the game then waited forever for a tick
 * it never got). There, a short sleep instead. */
#ifdef __EMSCRIPTEN__
#include <unistd.h>
#define HLE_SPIN()  usleep(50)
#define HLE_SPINS   200
#else
#define HLE_SPIN()  sched_yield()
#define HLE_SPINS   1000
#endif
/* PCRECOMP_PARALLEL=1 drops the machine lock: every guest thread then runs
 * lifted code on its own __thread register file at the same time. The lock
 * stays the default (exactly today's behaviour) because several HLE modules
 * still assume one machine at a time. */
static int g_parallel;
static pthread_mutex_t g_serial_mx;
static void serial_mx_init(void);
__attribute__((constructor)) static void read_parallel_switch(void) {
    const char *v = getenv("PCRECOMP_PARALLEL");
    g_parallel = v && strcmp(v, "1") == 0;
    serial_mx_init();
}
int hle_parallel_mode(void) { return g_parallel; }
/* Audio callbacks run on the host's audio thread, outside the guest machine
 * lock. They take the same serial queue as the graphics/audio shims so the
 * mixer and a guest thread never touch one device at the same time. */
void hle_serial_lock(void) { if (g_parallel) pthread_mutex_lock(&g_serial_mx); }
void hle_serial_unlock(void) { if (g_parallel) pthread_mutex_unlock(&g_serial_mx); }

/* Graphics and audio keep a single serial queue instead of the machine lock.
 * Recursive: a shim here may call back into the guest (hle_call_guest) and
 * reach another graphics/audio shim on the same thread. */
static void serial_mx_init(void) {
    pthread_mutexattr_t a;
    pthread_mutexattr_init(&a);
    pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
    pthread_mutex_init(&g_serial_mx, &a);
    pthread_mutexattr_destroy(&a);
}
/* Module-level classification, not a game special case: Direct3D/D3DX/GDI
 * touch one Metal renderer, DirectSound/waveOut/OpenAL share one device and
 * mixer. All other shims (heap, handles, events, files) have their own fine
 * locks from mehrkern-3 and need no serial queue. */
static int shim_is_serial(const char *n) {
    static const char *const pre[] = {
        "D3D", "d3d", "IDirect3D", "Direct3D", "DirectDraw", "DD", 
        "GDI", "gdi", "HDC", "alc", "al", "AL", "DirectSound", "IDirectSound",
        "ds", "DS", "waveOut", "waveIn", "mci", "Mixer", "mixer", NULL
    };
    if (!n) return 0;
    for (int i = 0; pre[i]; i++) if (!strncmp(n, pre[i], strlen(pre[i]))) return 1;
    return 0;
}

static pthread_mutex_t g_mach = PTHREAD_MUTEX_INITIALIZER;
static int      g_waiters;     /* threads blocked in mach_take */
static unsigned g_owner_gen;   /* bumped on every take */

extern volatile unsigned hle_dbg_takes;
/* A thread letting a waiter have the machine waits for it to be taken. It
 * spun on sched_yield until then, a system call a turn: on macOS a game that
 * hands over often (Theme Park World, at every import while its other threads
 * want a turn) spent a twentieth of its main thread there. Off the browser it
 * sleeps on a condition variable instead, which the taker signals, for at
 * most 2 ms (a missed signal costs no more than that). */
#ifndef __EMSCRIPTEN__
static pthread_mutex_t g_hand_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_hand_cv = PTHREAD_COND_INITIALIZER;
static int             g_hand_watchers;
#endif

/* In parallel mode mach_take() bumps the generation without holding g_mach,
 * while hle_block_begin()/hand_wait()/hle_yield() read it from other threads.
 * Same for the waiter/watcher counters: every access is an atomic operation,
 * so the parallel path has no data race and the serial path keeps its order. */
static inline unsigned owner_gen_get(void) {
    return __atomic_load_n(&g_owner_gen, __ATOMIC_ACQUIRE);
}
static inline void owner_gen_bump(void) {
    __atomic_fetch_add(&g_owner_gen, 1u, __ATOMIC_RELAXED);
}
static inline int waiters_get(void) {
    return __atomic_load_n(&g_waiters, __ATOMIC_ACQUIRE);
}
static inline void waiters_add(int d) {
    __atomic_fetch_add(&g_waiters, d, __ATOMIC_RELAXED);
}
#ifndef __EMSCRIPTEN__
static inline int hand_watchers_get(void) {
    return __atomic_load_n(&g_hand_watchers, __ATOMIC_ACQUIRE);
}
static inline void hand_watchers_add(int d) {
    __atomic_fetch_add(&g_hand_watchers, d, __ATOMIC_RELAXED);
}
#endif
int hle_debug_waiters(void) { return waiters_get(); }

static void mach_take(void) {
    if (g_parallel) { owner_gen_bump(); return; }   /* no global register file to protect */
    waiters_add(1);
    pthread_mutex_lock(&g_mach);
    waiters_add(-1);
    owner_gen_bump();
    hle_dbg_takes++;
#ifndef __EMSCRIPTEN__
    __sync_synchronize();                     /* the new owner, before reading the watchers */
    if (hand_watchers_get()) {
        pthread_mutex_lock(&g_hand_mx);
        pthread_cond_broadcast(&g_hand_cv);
        pthread_mutex_unlock(&g_hand_mx);
    }
#endif
}
/* Until another thread has taken the machine since gen, nobody waits for it,
 * or the turn has been long enough. */
static void hand_wait(unsigned gen) {
    if (g_parallel) return;                     /* nobody waits for the machine */
#ifdef __EMSCRIPTEN__
    for (int spins = 0; waiters_get() && owner_gen_get() == gen && spins < HLE_SPINS; spins++) HLE_SPIN();
#else
    if (!waiters_get() || owner_gen_get() != gen) return;
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 2000000;
    if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
    pthread_mutex_lock(&g_hand_mx);
    /* Recheck under the lock used by the broadcaster: a take between the
     * unlocked check above and here must not be missed. */
    if (waiters_get() && owner_gen_get() == gen) {
        hand_watchers_add(1);
        while (waiters_get() && owner_gen_get() == gen)
            if (pthread_cond_timedwait(&g_hand_cv, &g_hand_mx, &ts)) break;
        hand_watchers_add(-1);
    }
    pthread_mutex_unlock(&g_hand_mx);
#endif
}

/* The last-import name is global (its declaration lives in win32hle.h), so
 * in parallel mode the writes in shim_entry and the snapshots here need a
 * small lock; the registers themselves are already __thread. */
static pthread_mutex_t g_trace_mx = PTHREAD_MUTEX_INITIALIZER;

typedef struct {
    uint32_t eax, ecx, edx, esp, ebx, esi, edi, ebp, fs, cur;
    const char *cur_import;
    double   st[8];
    int      fp_top;
    uint16_t fpu_cw;
    uint64_t mm[8];
} regs_t;

static void regs_save(regs_t *r) {
    r->eax=g_eax; r->ecx=g_ecx; r->edx=g_edx; r->esp=g_esp;
    r->ebx=g_ebx; r->esi=g_esi; r->edi=g_edi; r->ebp=g_ebp;
    r->fs=g_fs_base; r->cur=g_cur_func;
    if (g_parallel) pthread_mutex_lock(&g_trace_mx);
    r->cur_import=g_cur_import;
    if (g_parallel) pthread_mutex_unlock(&g_trace_mx);
    memcpy(r->st, X87_TOP, sizeof r->st); r->fp_top=g_fp_top; r->fpu_cw=g_fpu_cw;
    memcpy(r->mm, g_mm, sizeof g_mm);
}
static void regs_load(const regs_t *r) {
    g_eax=r->eax; g_ecx=r->ecx; g_edx=r->edx; g_esp=r->esp;
    g_ebx=r->ebx; g_esi=r->esi; g_edi=r->edi; g_ebp=r->ebp;
    g_fs_base=r->fs; g_cur_func=r->cur;
    if (g_parallel) pthread_mutex_lock(&g_trace_mx);
    g_cur_import=r->cur_import;
    if (g_parallel) pthread_mutex_unlock(&g_trace_mx);
    memcpy(X87_TOP, r->st, sizeof r->st); g_fp_top=r->fp_top; g_fpu_cw=r->fpu_cw;
    memcpy(g_mm, r->mm, sizeof g_mm);
}

/* A guest thread's stack and simulated TIB. Lifted code reads fs:[n] as
 * MEM32(g_fs_base + n); the host's own TLS stays separate, so a guest SEH frame
 * never lands on a chain the host walks. */
#define GUEST_STACK (4u << 20)

#define MAX_STATIC_TLS 16
static struct { uint32_t va, size, zero; } g_stls[MAX_STATIC_TLS];
static int g_stls_n;
int hle_static_tls_add(uint32_t template_va, uint32_t template_size, uint32_t zero_fill) {
    if (g_stls_n >= MAX_STATIC_TLS) hle_fatal("too many images with static TLS");
    g_stls[g_stls_n].va = template_va;
    g_stls[g_stls_n].size = template_size;
    g_stls[g_stls_n].zero = zero_fill;
    return g_stls_n++;
}
/* fs:[0x2C], ThreadLocalStoragePointer: one block per image, copied from its template */
static uint32_t make_static_tls(void) {
    uint32_t *arr = hle_alloc(4 * MAX_STATIC_TLS);
    if (!arr) hle_fatal("no guest memory for a thread's TLS");
    for (int i = 0; i < g_stls_n; i++) {
        uint8_t *b = hle_alloc(g_stls[i].size + g_stls[i].zero + 16);
        if (!b) hle_fatal("no guest memory for a thread's TLS block");
        if (g_stls[i].size) memcpy(b, hle_ptr(g_stls[i].va), g_stls[i].size);
        arr[i] = hle_va(b);
    }
    return hle_va(arr);
}

static uint32_t make_tib(uint32_t lo, uint32_t hi) {
    uint32_t *t = (uint32_t *)hle_alloc(0x1000);
    if (!t) hle_fatal("no guest memory for a thread block");
    t[0]        = 0xFFFFFFFFu;                 /* ExceptionList: end of chain */
    t[1]        = hi;                          /* StackBase                   */
    t[2]        = lo;                          /* StackLimit                  */
    t[0x18/4]   = hle_va(t);                   /* Self (fs:[0x18])            */
    t[0x2C/4]   = make_static_tls();           /* ThreadLocalStoragePointer   */
    return hle_va(t);
}

typedef struct { int depth, inited; } mstate;
static __thread mstate g_ms;

void mach_enter(void) {
    if (g_ms.depth++ == 0) {
        if (!g_ms.inited) {
            uint32_t lo = hle_vm_reserve(0, GUEST_STACK);
            if (!lo) hle_fatal("no guest memory for a thread's stack");
            g_esp     = lo + GUEST_STACK - 64;
            g_fs_base = make_tib(lo, lo + GUEST_STACK);
            g_fpu_cw  = 0x027F;
            g_mxcsr   = 0x1F80;
            /* Bind this thread's context view to its own register objects. */
            g_guest_cpu = &g_guest_cpu_ctx;
            g_guest_cpu_ctx.r_eax = &g_eax;   g_guest_cpu_ctx.r_ecx = &g_ecx;
            g_guest_cpu_ctx.r_edx = &g_edx;   g_guest_cpu_ctx.r_esp = &g_esp;
            g_guest_cpu_ctx.r_ebx = &g_ebx;   g_guest_cpu_ctx.r_esi = &g_esi;
            g_guest_cpu_ctx.r_edi = &g_edi;   g_guest_cpu_ctx.r_ebp = &g_ebp;
            g_guest_cpu_ctx.r_st = g_st;      g_guest_cpu_ctx.r_fp_top = &g_fp_top;
            g_guest_cpu_ctx.r_fpu_cw = &g_fpu_cw;
            g_guest_cpu_ctx.r_mm = g_mm;      g_guest_cpu_ctx.r_xmm = g_xmm;
            g_guest_cpu_ctx.r_mxcsr = &g_mxcsr;
            g_guest_cpu_ctx.r_fs_base = &g_fs_base;
            g_guest_cpu_ctx.r_gs_base = &g_gs_base;
            g_ms.inited = 1;
        }
        mach_take();
    }
}
void mach_leave(void) {
    if (--g_ms.depth == 0 && !g_parallel) {
        pthread_mutex_unlock(&g_mach);
    }
}

/* Give the machine up around a wait (a Sleep, an event, a contended critical
 * section). Each thread owns its own __thread g_guest_cpu, so no register
 * save/restore is needed across lock switches. */
static __thread unsigned g_block_gen;
void hle_block_begin(void) {
    if (!g_ms.depth || g_parallel) return;
    g_block_gen = owner_gen_get();
    pthread_mutex_unlock(&g_mach);
}
/* The mutex is not fair: a thread that gives the machine up for a moment
 * (a wait with no timeout, polled in a loop) took it straight back, and a
 * timer callback waiting for the machine while holding a game mutex never
 * ran, so the loop polling that mutex never ended. Coming back, a thread
 * first lets a waiter have its turn. */
void hle_block_end(void) {
    if (!g_ms.depth || g_parallel) return;
    hand_wait(g_block_gen);
    mach_take();
}

/* Let a waiting thread have the machine, if there is one. The mutex is not
 * fair, so this waits until someone else has actually taken it. */
volatile unsigned hle_dbg_yields, hle_dbg_handed, hle_dbg_timeouts, hle_dbg_takes;
void hle_yield(void) {
    if (g_parallel || !waiters_get() || !g_ms.depth) return;
    unsigned gen = owner_gen_get();
    hle_dbg_yields++;
    hle_block_begin();
    hand_wait(gen);
    if (owner_gen_get() != gen) hle_dbg_handed++; else if (waiters_get()) hle_dbg_timeouts++;
    hle_block_end();
}

/* ------------------------------------------------------------- dispatch
 * recomp_lookup searches the generated dispatch table (declared extern in
 * recomp_types.h; defined by the lifted program, or the selftest). */
/* Small recent-target cache for the binary search. It stores only an index
 * into the immutable dispatch table, and rechecks that entry's address: a
 * concurrent overwrite of a slot can therefore at worst cost a binary search,
 * never return the wrong function. A global (not per-thread) table avoids the
 * TLS lookup on macOS, which cost more than the search it replaced. */
#define LOOKUP_CACHE_N 16u
static uint32_t g_lookup_idx[LOOKUP_CACHE_N];           /* 0: empty, else mid + 1 */
recomp_func_t recomp_lookup(uint32_t va) {
    unsigned slot = (va ^ (va >> 12)) & (LOOKUP_CACHE_N - 1u);
    uint32_t cached = g_lookup_idx[slot];
    if (cached && recomp_dispatch_table[cached - 1].address == va)
        return recomp_dispatch_table[cached - 1].func;
    uint32_t lo = 0, hi = recomp_dispatch_count;
    while (lo < hi) {
        uint32_t mid = lo + (hi - lo) / 2, m = recomp_dispatch_table[mid].address;
        if (m == va) { g_lookup_idx[slot] = mid + 1; return recomp_dispatch_table[mid].func; }
        if (m < va) lo = mid + 1; else hi = mid;
    }
    return NULL;
}
recomp_func_t recomp_lookup_manual(uint32_t va) { (void)va; return NULL; }

/* --------------------------------------------------------- shim registry
 * Each shim gets a synthetic VA in a reserved range that no real image uses. */
#define SHIM_BASE  0x7F000000u
#define SHIM_STEP  16u
#define MAX_SHIMS  4096
static struct { const char *name; recomp_func_t fn; uint32_t va; } g_shim[MAX_SHIMS];
static int g_shim_n;

int win32hle_register(const win32hle_shim *shims) {
    int added = 0;
    for (; shims->name; shims++) {
        if (g_shim_n >= MAX_SHIMS) hle_fatal("too many shims");
        g_shim[g_shim_n].name = shims->name;
        g_shim[g_shim_n].fn   = shims->fn;
        g_shim[g_shim_n].va   = SHIM_BASE + SHIM_STEP * (uint32_t)g_shim_n;
        g_shim_n++; added++;
    }
    return added;
}
/* Data imports: an IAT slot that must hold the address of a variable, not of
 * code (msvcrt's _acmdln, _adjust_fdiv, _iob...). A provider is asked for the
 * variable's guest address when the import is bound, so it can fill the
 * variable from state the host set up before the bind (the command line). */
#define MAX_DATA 64
static struct { const char *name; uint32_t (*provide)(void); } g_data[MAX_DATA];
static int g_data_n;
void hle_register_data(const char *name, uint32_t (*provide)(void)) {
    if (g_data_n >= MAX_DATA) hle_fatal("too many data imports");
    g_data[g_data_n].name = name;
    g_data[g_data_n++].provide = provide;
}

uint32_t hle_resolve(const char *name) {
    for (int i = 0; i < g_data_n; i++)
        if (!strcmp(g_data[i].name, name)) return g_data[i].provide();
    for (int i = 0; i < g_shim_n; i++)
        if (!strcmp(g_shim[i].name, name)) return g_shim[i].va;
    return 0;
}
const char *hle_name(uint32_t va) {
    for (int i = 0; i < g_shim_n; i++) if (g_shim[i].va == va) return g_shim[i].name;
    return NULL;
}

/* The shim VA last dispatched, so the unimplemented-import stub can name itself
 * (its fn is shared, so it learns which import it is from here). */
static __thread uint32_t g_last_import_va;

/* An import VA that is one of our synthetic shim VAs resolves to its shim,
 * entered through shim_entry: the lookup and the call are back to back on the
 * thread that holds the machine, so the index passes through a global. */
static __thread uint32_t g_pending_shim;
/* Per-import time (inclusive: a shim that runs guest callbacks counts them)
 * on the thread that called hle_mark_main_thread (the game's main loop, so a
 * worker blocked in a wait does not hide what the loop does), and the import
 * that thread runs now (-1: guest code), for a host's performance log. Off
 * until hle_shim_timing is set: the clock (hle_ticks) is read twice a call. */
int hle_shim_timing;
uint64_t hle_shim_ns_main[MAX_SHIMS];
volatile int hle_in_shim_main = -1;
static __thread int t_is_main;
void hle_mark_main_thread(void) { t_is_main = 1; }
int hle_shim_total(void) { return g_shim_n; }
const char *hle_shim_name_at(int i) { return i >= 0 && i < g_shim_n ? g_shim[i].name : NULL; }
/* A monotonic clock that is cheap enough for a game's time polls. On macOS
 * mach_absolute_time is a user-space read; elsewhere use the vDSO-backed
 * CLOCK_MONOTONIC. Both count from the same boot epoch as before. */
#ifdef __APPLE__
#include <mach/mach_time.h>
static mach_timebase_info_data_t g_tb;
static pthread_once_t g_tb_once = PTHREAD_ONCE_INIT;
static void init_timebase(void) { mach_timebase_info(&g_tb); }
#endif
uint64_t hle_mono_ns(void) {
#ifdef __APPLE__
    pthread_once(&g_tb_once, init_timebase);
    uint64_t t = mach_absolute_time();
    return t * (uint64_t)g_tb.numer / (uint64_t)g_tb.denom;
#else
    struct timespec t; clock_gettime(CLOCK_MONOTONIC, &t);
    return (uint64_t)t.tv_sec * 1000000000ull + (uint64_t)t.tv_nsec;
#endif
}
/* A cheaper clock for short spans: the CPU's time-stamp counter, a few cycles
 * to read where CLOCK_MONOTONIC takes tens of ns, scaled to ns by
 * hle_tsc_calibrate. Until that finds a constant-rate counter, ticks are ns
 * from CLOCK_MONOTONIC. */
static volatile uint64_t g_tsc_mul;              /* ns per tick, 32.32 fixed point; 0: no counter */
#if (defined(__x86_64__) || defined(__i386__)) && !defined(__EMSCRIPTEN__)
#include <x86intrin.h>
uint64_t hle_ticks(void) { return g_tsc_mul ? __rdtsc() : hle_mono_ns(); }
void hle_tsc_calibrate(void) {
    static uint64_t tsc0, ns0;
    static int ok = -1;
    if (ok < 0) {
        char line[4096]; ok = 0;
        FILE *f = fopen("/proc/cpuinfo", "r");
        while (f && fgets(line, sizeof line, f))
            if (!strncmp(line, "flags", 5)) { ok = strstr(line, " constant_tsc") && strstr(line, " nonstop_tsc"); break; }
        if (f) fclose(f);
        if (!ok) return;
        tsc0 = __rdtsc(), ns0 = hle_mono_ns();
        struct timespec d = { 0, 20000000 };    /* 20 ms: 1e-4 at worst; later calls refine it */
        nanosleep(&d, NULL);
    }
    if (!ok) return;
    uint64_t t = __rdtsc(), n = hle_mono_ns();
    if (t > tsc0 && n > ns0) g_tsc_mul = (uint64_t)((double)(n - ns0) / (double)(t - tsc0) * 4294967296.0);
}
#else
uint64_t hle_ticks(void) { return hle_mono_ns(); }
void hle_tsc_calibrate(void) {}
#endif
uint64_t hle_ticks_ns(uint64_t d) {
    uint64_t m = g_tsc_mul;
#if defined(__SIZEOF_INT128__)
    return m ? (uint64_t)(((unsigned __int128)d * m) >> 32) : d;
#else
    return m ? (d >> 32) * m + (((d & 0xFFFFFFFFu) * m) >> 32) : d;
#endif
}
static void shim_entry(void) {
    uint32_t i = g_pending_shim;
    const char *name = g_shim[i].name;
    int serial = g_parallel && shim_is_serial(name);
    if (serial) pthread_mutex_lock(&g_serial_mx);
    if (waiters_get()) hle_yield();
    g_last_import_va = g_shim[i].va;                     /* again: the thread that ran meanwhile set its own */
    if (g_parallel) pthread_mutex_lock(&g_trace_mx);
    const char *prev_import = g_cur_import;
    g_cur_import = name;
    if (g_parallel) pthread_mutex_unlock(&g_trace_mx);
    int diag = hle_exitdiag_enabled() ? hle_exitdiag_enter(name, g_esp) : -1;
    if (!(hle_shim_timing && t_is_main)) {
        g_shim[i].fn();
        if (diag >= 0) hle_exitdiag_leave(diag, g_eax);
        if (g_parallel) pthread_mutex_lock(&g_trace_mx);
        g_cur_import = prev_import;
        if (g_parallel) pthread_mutex_unlock(&g_trace_mx);
        if (serial) pthread_mutex_unlock(&g_serial_mx);
        return;
    }
    int outer = hle_in_shim_main;
    hle_in_shim_main = (int)i;
    uint64_t t0 = hle_ticks();
    g_shim[i].fn();
    if (diag >= 0) hle_exitdiag_leave(diag, g_eax);
    hle_shim_ns_main[i] += hle_ticks_ns(hle_ticks() - t0);
    hle_in_shim_main = outer;
    if (g_parallel) pthread_mutex_lock(&g_trace_mx);
    g_cur_import = prev_import;
    if (g_parallel) pthread_mutex_unlock(&g_trace_mx);
    if (serial) pthread_mutex_unlock(&g_serial_mx);
}
/* recomp_types.h's recomp_is_import: imports first, never cached */
static int is_import_va(uint32_t va) { return va >= SHIM_BASE && va < SHIM_BASE + SHIM_STEP * (uint32_t)g_shim_n; }
__attribute__((constructor)) static void install_import_test(void) { recomp_is_import = is_import_va; }
recomp_func_t recomp_lookup_import(uint32_t va) {
    if (va < SHIM_BASE || va >= SHIM_BASE + SHIM_STEP * (uint32_t)g_shim_n) return NULL;
    uint32_t i = (va - SHIM_BASE) / SHIM_STEP;
    if (i < (uint32_t)g_shim_n && g_shim[i].va == va) {
        g_last_import_va = va;
        if (win32hle_trace) fprintf(stderr, "[hle] %s\n", g_shim[i].name);
        g_pending_shim = i;
        return shim_entry;
    }
    return NULL;
}

/* Permissive bind: unresolved imports bind here instead of failing. A stdcall
 * import can't be a silent no-op (it would not pop its args and the stack would
 * drift), so this names itself from the last-dispatched VA and stops — giving
 * the exact import the running program reached and who called it. Implement
 * that import, rerun, get the next. */
static void hle_unimplemented(void) {
    const char *nm = hle_name(g_last_import_va);
    hle_fatal("unimplemented import %s (0x%08X) called from guest 0x%08X",
              nm ? nm : "?", g_last_import_va, g_cur_func);
}

/* Resolve a name to a shim VA, or register a self-naming stub for it and return
 * that. Used as the resolver for a permissive bind. */
uint32_t hle_resolve_or_stub(const char *name) {
    uint32_t va = hle_resolve(name);
    if (va) return va;
    if (g_shim_n >= MAX_SHIMS) hle_fatal("too many shims");
    /* names from the IAT outlive the bind; the loader's image is mapped for the
     * whole run, so keeping the pointer is safe. */
    g_shim[g_shim_n].name = name;
    g_shim[g_shim_n].fn   = hle_unimplemented;
    g_shim[g_shim_n].va   = SHIM_BASE + SHIM_STEP * (uint32_t)g_shim_n;
    return g_shim[g_shim_n++].va;
}

/* ------------------------------------------------------- native -> guest */
uint32_t hle_call_guest(uint32_t va, int nargs, const uint32_t *args) {
    mach_enter();
    recomp_func_t f = recomp_lookup(va);       /* under the machine: shim_entry's index is shared */
    if (!f) f = recomp_lookup_import(va);
    if (!f) hle_fatal("no lifted function at 0x%08X", va);
    regs_t saved; regs_save(&saved);
    for (int i = nargs - 1; i >= 0; i--) PUSH32(g_esp, args[i]);
    PUSH32(g_esp, RECOMP_RETADDR);
    f();
    uint32_t eax = g_eax;
    regs_load(&saved);
    mach_leave();
    return eax;
}

/* Loops in lifted code hand the machine over too (RECOMP_BACKEDGE). A loop
 * whose other thread is waiting to take the machine used to yield on every
 * hook call, so each one saved the registers, waited for a handover and took
 * the machine back. Giving a waiter a turn within four hook calls is enough
 * (a hook call is already RECOMP_YIELD_EVERY backedges), and cuts that churn. */
void hle_yield_backedge(void) {
    static __thread unsigned skip;
    if (!waiters_get() || !g_ms.depth) return;
    if (++skip < 4u) return;
    skip = 0;
    hle_yield();
}
static void yield_hook(void) { hle_yield_backedge(); }
__attribute__((constructor)) static void install_yield_hook(void) { recomp_yield_hook = yield_hook; }

/* ---------------------------------------------------------- handles
 * Kernel objects the guest holds by HANDLE: files, find searches, events,
 * mutexes... A handle is 0x100 + 4*slot (never 0, never INVALID_HANDLE_VALUE),
 * typed so a file call given an event's handle fails as on Windows. Each type
 * may register a closer for CloseHandle. Guest code calls these under the
 * machine; a host thread that touches the table must hold it too. */
#define MAX_HANDLES 4096
static struct { int type; void *obj; } g_handle[MAX_HANDLES];
/* Counts the objects a slot has held, so a wait can tell that its handle was
 * closed and the number handed to another object meanwhile. */
static uint32_t g_handle_gen[MAX_HANDLES];
uint32_t hle_handle_gen(uint32_t h) {
    uint32_t i = (h - 0x100u) / 4u;
    return h >= 0x100u && !(h & 3u) && i < MAX_HANDLES ? g_handle_gen[i] : 0u;
}
static void (*g_closer[32])(void *);
void (*hle_on_handle_close)(uint32_t h, int type);

uint32_t hle_handle_alloc(int type, void *obj) {
    for (int i = 1; i < MAX_HANDLES; i++)
        if (!g_handle[i].type) {
            g_handle_gen[i]++; g_handle[i].type = type; g_handle[i].obj = obj;
            uint32_t h = 0x100u + 4u * (uint32_t)i;
            SYNCTRACE("alloc h=0x%x type=%d obj=%p gen=%u tid=%u\n", h, type, obj, g_handle_gen[i], hle_thread_id());
            return h;
        }
    return 0;
}
static int handle_slot(uint32_t h) {
    if (h < 0x100u || (h & 3u)) return -1;
    uint32_t i = (h - 0x100u) / 4u;
    return i < MAX_HANDLES && g_handle[i].type ? (int)i : -1;
}
void *hle_handle_obj(uint32_t h, int type) {
    int i = handle_slot(h);
    return i >= 0 && (type == 0 || g_handle[i].type == type) ? g_handle[i].obj : NULL;
}
int hle_handle_type(uint32_t h) { int i = handle_slot(h); return i >= 0 ? g_handle[i].type : 0; }
void hle_handle_set_closer(int type, void (*fn)(void *)) { if (type > 0 && type < 32) g_closer[type] = fn; }
int hle_handle_close(uint32_t h) {
    int i = handle_slot(h);
    if (i < 0) return 0;
    int type = g_handle[i].type;
    void *obj = g_handle[i].obj;
    SYNCTRACE("close h=0x%x type=%d gen=%u tid=%u\n", h, type, g_handle_gen[i], hle_thread_id());
    g_handle[i].type = 0, g_handle[i].obj = NULL;
    if (hle_on_handle_close) hle_on_handle_close(h, type);
    if (type > 0 && type < 32 && g_closer[type]) g_closer[type](obj);
    return 1;
}
