/*
 * hle_trace.c - opt-in diagnostics for a guest that ends itself.
 *
 * A program compiles effects, prints >2000 frames and then
 * terminates itself with TerminateProcess(self, E_UNEXPECTED) after spawning
 * a helper process. From the HLE side the reason was invisible. This module
 * records the last HLE calls, writes, child processes, window messages and
 * the guest stack, and dumps them on exit or on a suspicious child. It does
 * not reverse-engineer anything and does not alter guest-visible behaviour.
 *
 * Everything here is behind HLE_EXITDIAG; with the variable absent the only
 * cost is one global-int test in shim_entry.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <pthread.h>
#include <unistd.h>
#include <limits.h>
#include <sys/types.h>
#include "win32hle.h"
#include "hle_trace.h"

#define CALL_RING 512u
#define WRITE_RING 50u
#define PROC_RING 16u
#define MSG_RING 50u
#define NARGS 10u
#define MAX_DATA 512u

/* hle_exitdiag_on is defined in host_lite.c so every host links without this
 * optional module; this constructor is the only one that turns it on. */

typedef struct {
    uint64_t seq;
    uint32_t thread;
    const char *name;
    uint32_t esp, args[NARGS], ret;
    uint8_t have_ret;
} call_t;

typedef struct {
    uint64_t thread;
    uint32_t handle, len, ret;
    char kind[16], path[260];
    uint32_t nbytes;
    uint8_t data[MAX_DATA];
} write_t;

typedef struct {
    char app[260], cmd[520], cwd[260];
    uint32_t flags, result;
    uint8_t env, wide;
} proc_t;

typedef struct {
    uint32_t hwnd, message, wParam, lParam;
    uint8_t delivered;
} msg_t;

static call_t  g_calls[CALL_RING];
static write_t g_writes[WRITE_RING];
static proc_t  g_procs[PROC_RING];
static msg_t   g_msgs[MSG_RING];
static uint64_t g_seq, g_wseq, g_pseq, g_mseq, g_start_ns;
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;

/* A handle -> guest path association learned from CreateFile, so a WriteFile
 * line can name its target. Kept small: only what fits in the diagnosis. */
typedef struct { uint32_t handle; char path[260]; } path_t;
#define MAX_PATHS 256u
static path_t g_paths[MAX_PATHS];
static unsigned g_paths_n;

/* Per-thread last error, keyed by the guest thread id hle_thread_id() gives. */
typedef struct { uint32_t thread, error; } err_t;
#define MAX_ERRS 64u
static err_t g_errs[MAX_ERRS];
static unsigned g_errs_n;

static const char *g_reason;
static uint8_t g_quit_close, g_quit_quit, g_quit_destroy;

/* ---- small guest-string readers (guest pointers only, bounded) ---- */
static int plausible(uint32_t va) { return va >= 0x10000u && va < 0x7F000000u; }
static void guest_ascii(uint32_t va, char *out, size_t n) {
    out[0] = 0;
    if (!va || !n) return;
    if (!plausible(va) || !hle_ptr(va)) { snprintf(out, n, "<va:0x%08X>", va); return; }
    const uint8_t *p = (const uint8_t *)hle_ptr(va);
    size_t k = 0;
    while (k + 1 < n && p[k] && k < 4096) { out[k] = (char)p[k]; k++; }
    out[k] = 0;
}
static void guest_wide(uint32_t va, char *out, size_t n) {
    out[0] = 0;
    if (!va || !n) return;
    if (!plausible(va) || !hle_ptr(va)) { snprintf(out, n, "<va:0x%08X>", va); return; }
    const uint16_t *w = (const uint16_t *)hle_ptr(va);
    size_t k = 0;
    while (k + 1 < n && w[k] && k < 4096) {
        unsigned c = w[k++];
        out[k - 1] = c < 0x80 ? (char)c : '?';
    }
    out[k] = 0;
}
static void remember_path(uint32_t handle, const char *path) {
    if (!path || !*path || !handle || handle == 0xFFFFFFFFu) return;
    for (unsigned i = 0; i < g_paths_n; i++)
        if (g_paths[i].handle == handle) { snprintf(g_paths[i].path, sizeof g_paths[i].path, "%s", path); return; }
    if (g_paths_n < MAX_PATHS) {
        snprintf(g_paths[g_paths_n].path, sizeof g_paths[g_paths_n].path, "%s", path);
        g_paths[g_paths_n++].handle = handle;
    }
}
static const char *path_of(uint32_t handle) {
    for (unsigned i = 0; i < g_paths_n; i++) if (g_paths[i].handle == handle) return g_paths[i].path;
    return "";
}
static void remember_error(uint32_t thread, uint32_t error) {
    for (unsigned i = 0; i < g_errs_n; i++)
        if (g_errs[i].thread == thread) { g_errs[i].error = error; return; }
    if (g_errs_n < MAX_ERRS) {
        g_errs[g_errs_n].thread = thread;
        g_errs[g_errs_n++].error = error;
    }
}
void hle_exitdiag_last_error(uint32_t code) {
    if (!hle_exitdiag_on) return;
    pthread_mutex_lock(&g_mx);
    remember_error(hle_thread_id(), code);
    pthread_mutex_unlock(&g_mx);
}

/* ---- hooking the shim dispatcher ---- */
int hle_exitdiag_enter(const char *name, uint32_t esp) {
    if (!hle_exitdiag_on) return -1;
    pthread_mutex_lock(&g_mx);
    unsigned slot = (unsigned)(g_seq % CALL_RING);
    call_t *c = &g_calls[slot];
    c->seq = g_seq++;
    c->thread = hle_thread_id();
    c->name = name;
    c->esp = esp;
    c->have_ret = 0;
    for (unsigned i = 0; i < NARGS; i++) c->args[i] = MEM32(esp + 4u + 4u * i);
    pthread_mutex_unlock(&g_mx);
    return (int)slot;
}

static int is_prefix(const char *s, const char *p) { return !strncmp(s, p, strlen(p)); }
static void note_message(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l, uint8_t delivered) {
    msg_t *m = &g_msgs[g_mseq++ % MSG_RING];
    m->hwnd = hwnd; m->message = msg; m->wParam = w; m->lParam = l; m->delivered = delivered;
    if (msg == 0x0010u) g_quit_close = 1;   /* WM_CLOSE */
    if (msg == 0x0012u) g_quit_quit = 1;    /* WM_QUIT */
    if (msg == 0x0002u) g_quit_destroy = 1; /* WM_DESTROY */
}
static const char *base_name(const char *p) {
    const char *b = p;
    for (const char *q = p; q && *q; q++) if (*q == '/' || *q == '\\') b = q + 1;
    return b;
}
static int suspicious_child(const char *app, const char *cmd) {
    char self[PATH_MAX] = "";
    if (hle_exe_path(self, sizeof self)) {
        const char *b = base_name(self);
        if (*b && ((app && strstr(app, b)) || (cmd && strstr(cmd, b)))) return 1;
    }
    return 0;
}

void hle_exitdiag_leave(int slot, uint32_t eax) {
    if (!hle_exitdiag_on || slot < 0 || (unsigned)slot >= CALL_RING) return;
    pthread_mutex_lock(&g_mx);
    call_t *c = &g_calls[slot];
    c->ret = eax;
    c->have_ret = 1;
    /* Captured after the shim, so direct g_last_error writes are seen too. */
    remember_error(c->thread, hle_get_last_error());
    const char *nm = c->name ? c->name : "";

    if (!strcmp(nm, "CreateFileA") && eax && eax != 0xFFFFFFFFu) {
        char p[260]; guest_ascii(c->args[0], p, sizeof p);
        remember_path(eax, p);
    } else if (!strcmp(nm, "CreateFileW") && eax && eax != 0xFFFFFFFFu) {
        char p[260]; guest_wide(c->args[0], p, sizeof p);
        remember_path(eax, p);
    }
    if (is_prefix(nm, "WriteFile") || is_prefix(nm, "WriteConsole")) {
        write_t *w = &g_writes[g_wseq++ % WRITE_RING];
        memset(w, 0, sizeof *w);
        w->thread = c->thread;
        w->handle = c->args[0];
        w->len = c->args[2];
        w->ret = eax;
        int cons = is_prefix(nm, "WriteConsole");
        int type = cons ? 0 : hle_handle_type(w->handle);
        if (cons) snprintf(w->kind, sizeof w->kind, "console");
        else if (w->handle == 0x11u || w->handle == 0x12u || w->handle == 0x13u)
            snprintf(w->kind, sizeof w->kind, "console-std");
        else if (type == 1) snprintf(w->kind, sizeof w->kind, "file");
        else if (type == 8) snprintf(w->kind, sizeof w->kind, "socket");
        else snprintf(w->kind, sizeof w->kind, type ? "handle-type-%d" : "unknown", type);
        snprintf(w->path, sizeof w->path, "%s", cons ? "" : path_of(w->handle));
        uint32_t va = c->args[1], n = w->len;
        if (n > MAX_DATA) n = MAX_DATA;
        if (n && plausible(va) && hle_ptr(va)) {
            memcpy(w->data, hle_ptr(va), n);
            w->nbytes = n;
        }
    }
    if (!strcmp(nm, "CreateProcessA") || !strcmp(nm, "CreateProcessW")) {
        int wide = !strcmp(nm, "CreateProcessW");
        proc_t *p = &g_procs[g_pseq++ % PROC_RING];
        memset(p, 0, sizeof *p);
        if (wide) {
            guest_wide(c->args[0], p->app, sizeof p->app);
            guest_wide(c->args[1], p->cmd, sizeof p->cmd);
            guest_wide(c->args[7], p->cwd, sizeof p->cwd);
        } else {
            guest_ascii(c->args[0], p->app, sizeof p->app);
            guest_ascii(c->args[1], p->cmd, sizeof p->cmd);
            guest_ascii(c->args[7], p->cwd, sizeof p->cwd);
        }
        p->flags = c->args[5];
        p->env = c->args[6] != 0;
        p->wide = (uint8_t)wide;
        p->result = eax;
        if (suspicious_child(p->app, p->cmd)) g_reason = "CreateProcess(self)";
    }
    /* Window messages that never reach a window procedure (WM_QUIT) and
     * messages the guest posts/sends become visible here too. */
    if (!strcmp(nm, "PostQuitMessage")) note_message(0, 0x0012u, c->args[0], 0, 0);
    else if (!strcmp(nm, "PostMessageA") || !strcmp(nm, "PostMessageW") ||
             !strcmp(nm, "SendMessageA") || !strcmp(nm, "SendMessageW"))
        note_message(c->args[0], c->args[1], c->args[2], c->args[3], 0);
    pthread_mutex_unlock(&g_mx);
}

/* user32.c calls this for every message delivered to a window procedure. */
static void (*g_prev_proc_hook)(uint32_t, uint32_t, uint32_t, uint32_t);
static void exitdiag_proc_hook(uint32_t hwnd, uint32_t msg, uint32_t w, uint32_t l) {
    if (hle_exitdiag_on) {
        pthread_mutex_lock(&g_mx);
        note_message(hwnd, msg, w, l, 1);
        pthread_mutex_unlock(&g_mx);
    }
    if (g_prev_proc_hook) g_prev_proc_hook(hwnd, msg, w, l);
}

/* ---- report ---- */
static void name_of(uint32_t va, char *out, size_t n) {
    const char *nm = hle_name(va);
    if (nm) { snprintf(out, n, "%s", nm); return; }
    uint32_t best = 0;
    for (uint32_t i = 0; i < recomp_dispatch_count; i++) {
        uint32_t a = recomp_dispatch_table[i].address;
        if (a <= va && a >= best) best = a;
    }
    if (best) snprintf(out, n, "func@0x%08X+0x%X", best, va - best);
    else snprintf(out, n, "?");
}
static void dump_hex(FILE *f, const uint8_t *d, uint32_t n) {
    for (uint32_t i = 0; i < n; i++) {
        if (i % 16 == 0) fputs("\n    hex ", f);
        fprintf(f, "%02X", d[i]);
    }
    fputc('\n', f);
}
static void dump_stack(FILE *f) {
    uint32_t ra = MEM32(g_esp);
    uint32_t ebp = g_ebp;
    char nm[128];
    for (int i = 0; i < 16; i++) {
        uint32_t a = i == 0 ? ra : (plausible(ebp) ? MEM32(ebp + 4u) : 0u);
        if (!a) break;
        if (a == RECOMP_RETADDR) snprintf(nm, sizeof nm, "host-entry-marker");
        else name_of(a, nm, sizeof nm);
        fprintf(f, "frame %d ret=0x%08X name=%s\n", i, a, nm);
        if (i > 0) {
            if (!plausible(ebp)) break;
            uint32_t next = MEM32(ebp);
            if (next <= ebp || !plausible(next)) break;
            ebp = next;
        }
    }
}

void hle_exitdiag_flush(const char *reason, int code) {
    if (!hle_exitdiag_on) return;
    char path[PATH_MAX], dir[PATH_MAX];
    const char *d = getenv("HLE_EXITDIAG_DIR");
    if (!d || !*d) d = "/tmp";
    snprintf(dir, sizeof dir, "%s", d);
    snprintf(path, sizeof path, "%s/exit-%ld.txt", dir, (long)getpid());

    pthread_mutex_lock(&g_mx);
    FILE *f = fopen(path, "w");
    if (!f) { pthread_mutex_unlock(&g_mx); return; }
    fprintf(f, "=== HLE exit diagnostics ===\n");
    fprintf(f, "reason: %s\n", reason && *reason ? reason : g_reason ? g_reason : "hle_exit");
    fprintf(f, "exit_code: %d\n", code);
    fprintf(f, "pid: %ld\n", (long)getpid());
    fprintf(f, "time_since_start_ns: %llu\n", (unsigned long long)(hle_mono_ns() - g_start_ns));
    uint64_t presents = 0;
    for (unsigned i = 0; i < CALL_RING; i++)
        if (g_calls[i].name && strstr(g_calls[i].name, "Present")) presents++;
    fprintf(f, "present_calls: %llu (in last %u calls)\n", (unsigned long long)presents, CALL_RING);

    fprintf(f, "--- HLE call ring (last %u) ---\n", CALL_RING);
    uint64_t first = g_seq > CALL_RING ? g_seq - CALL_RING : 0;
    for (uint64_t k = first; k < g_seq; k++) {
        call_t *c = &g_calls[k % CALL_RING];
        fprintf(f, "call seq=%llu thread=%u name=%s args=", (unsigned long long)c->seq,
                c->thread, c->name ? c->name : "?");
        for (unsigned i = 0; i < NARGS; i++) fprintf(f, "%s%08X", i ? "," : "", c->args[i]);
        fprintf(f, " ret=%08X state=%s esp=%08X\n", c->ret, c->have_ret ? "returned" : "NO-RETURN", c->esp);
    }
    fprintf(f, "--- recent writes (last %u) ---\n", WRITE_RING);
    for (uint64_t k = 0; k < g_wseq && k < WRITE_RING; k++) {
        write_t *w = &g_writes[k % WRITE_RING];
        fprintf(f, "write thread=%u kind=%s handle=0x%08X path=%s len=%u ret=%u data_len=%u\n",
                (unsigned)w->thread, w->kind, w->handle, w->path[0] ? w->path : "-",
                w->len, w->ret, w->nbytes);
        char txt[128];
        uint32_t n = w->nbytes < sizeof txt - 1 ? w->nbytes : sizeof txt - 1;
        memcpy(txt, w->data, n); txt[n] = 0;
        fprintf(f, "  text=\"%s\"", txt);
        dump_hex(f, w->data, w->nbytes);
    }
    fprintf(f, "--- CreateProcess (last %u) ---\n", PROC_RING);
    for (uint64_t k = 0; k < g_pseq && k < PROC_RING; k++) {
        proc_t *p = &g_procs[k % PROC_RING];
        fprintf(f, "process app=\"%s\" cmd=\"%s\" cwd=\"%s\" flags=0x%08X env=%s result=%u suspicious=%s\n",
                p->app, p->cmd, p->cwd[0] ? p->cwd : "-", p->flags,
                p->env ? "yes" : "no", p->result,
                suspicious_child(p->app, p->cmd) ? "yes" : "no");
    }
    fprintf(f, "--- guest call chain (return addresses, 16 levels) ---\n");
    dump_stack(f);
    fprintf(f, "--- open handles ---\n");
    for (unsigned i = 1; i < 4096; i++) {
        uint32_t h = 0x100u + 4u * i;
        int type = hle_handle_type(h);
        if (type) fprintf(f, "handle=0x%08X type=%d path=%s\n", h, type, path_of(h));
    }
    fprintf(f, "--- last GetLastError per thread ---\n");
    for (unsigned i = 0; i < g_errs_n; i++)
        fprintf(f, "thread=%u last_error=%u\n", g_errs[i].thread, g_errs[i].error);
    fprintf(f, "--- window messages (last %u) ---\n", MSG_RING);
    for (uint64_t k = 0; k < g_mseq && k < MSG_RING; k++) {
        msg_t *m = &g_msgs[k % MSG_RING];
        fprintf(f, "message hwnd=0x%08X msg=0x%04X wParam=0x%08X lParam=0x%08X %s\n",
                m->hwnd, m->message, m->wParam, m->lParam,
                m->delivered ? "delivered-to-window-proc" : "posted-or-sent");
    }
    fprintf(f, "quit_messages: WM_CLOSE=%u WM_QUIT=%u WM_DESTROY=%u\n",
            g_quit_close, g_quit_quit, g_quit_destroy);
    fclose(f);
    pthread_mutex_unlock(&g_mx);
}

/* ---- enable / chaining ---- */
static void (*g_prev_on_exit)(int code);
static void exitdiag_on_exit(int code) {
    hle_exitdiag_flush("hle_exit", code);
    if (g_prev_on_exit) g_prev_on_exit(code);
}
__attribute__((constructor)) static void exitdiag_init(void) {
    const char *on = getenv("HLE_EXITDIAG");
    if (!on || !*on) return;
    hle_exitdiag_on = 1;
    g_start_ns = hle_mono_ns();
    g_prev_on_exit = hle_on_exit;
    hle_on_exit = exitdiag_on_exit;
    g_prev_proc_hook = hle_proc_hook;
    hle_proc_hook = exitdiag_proc_hook;
}
