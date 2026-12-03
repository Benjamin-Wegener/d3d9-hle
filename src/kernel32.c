/*
 * kernel32.c - win32hle KERNEL32 core on libc / POSIX: process, heap and
 * virtual memory, time, errors, lstr*, synchronisation (critical sections,
 * events, mutexes, waits, Interlocked*), thread-local storage, and the
 * console/serial/process calls a game links but has no use for on a host.
 * See win32hle.h for the shim ABI (A32/APTR/ASTR in, RET/RETP/RETV out).
 *
 * Guest threads run one at a time (the machine lock), so the guest-side state
 * here (a CRITICAL_SECTION's fields, an event's flag) needs no lock of its own:
 * a wait gives the machine up (hle_block_begin/end) and looks again.
 */
#define _GNU_SOURCE   /* clock_gettime, usleep, MAP_ANONYMOUS */
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>
#include <unistd.h>
#include <pthread.h>
#include <sched.h>
#include <sys/stat.h>
#include <sys/wait.h>
#include <spawn.h>
#include <signal.h>
#include <errno.h>
#include <fcntl.h>
#include <limits.h>
#include <ctype.h>
#include <dirent.h>
#include "win32hle.h"
#include "hle_process.h"
#include "host.h"
#include "hle_trace.h"
#include "hle_synctrace.h"
extern char **environ;
__attribute__((weak)) int hle_file_fd(uint32_t h);   /* kernel32_ext.c when linked */
__attribute__((weak)) int hle_file_fd(uint32_t h) { (void)h; return -1; }
__attribute__((weak)) int hle_file_signalled(uint32_t h);
__attribute__((weak)) int hle_file_signalled(uint32_t h) { (void)h; return -1; }

/* hle_process.c: real child processes of the same translated program. */
extern void  hle_process_register(pid_t pid);
extern void  hle_process_unregister(pid_t pid);
extern void  hle_process_kill_children(void);
extern void  hle_process_resume(pid_t pid);
extern void  hle_process_image_path(char *out, size_t n);
extern int   hle_process_is_self(const char *app, const char *cmdline, char *image_out, size_t n);

/* Hosts/tests that do not link hle_process.c still link: these weak defaults
 * keep the old CreateProcess cache path and the no-child exit path. */
__attribute__((weak)) void hle_process_register(pid_t pid) { (void)pid; }
__attribute__((weak)) void hle_process_unregister(pid_t pid) { (void)pid; }
__attribute__((weak)) void hle_process_kill_children(void) {}
__attribute__((weak)) void hle_process_resume(pid_t pid) { (void)pid; }
__attribute__((weak)) void hle_process_image_path(char *out, size_t n) { if (n) out[0] = 0; }
__attribute__((weak)) int hle_process_is_self(const char *app, const char *cmdline,
                                              char *image_out, size_t n) {
    (void)app; (void)cmdline; (void)image_out; (void)n; return 0;
}
__attribute__((weak)) hle_child_env_t hle_process_child_env(const char *cmdline, int no_window) {
    (void)cmdline; (void)no_window;
    hle_child_env_t r = { NULL, 0 };
    int n = 0; while (environ && environ[n]) n++;
    char **e = (char **)calloc((size_t)n + 1, sizeof *e);
    if (!e) return r;
    for (int i = 0; i < n; i++) e[i] = environ[i];
    r.envp = e;
    r.inherited = n;
    return r;
}
__attribute__((weak)) void hle_process_env_free(hle_child_env_t *e) {
    if (e && e->envp) { free(e->envp); e->envp = NULL; }
}
__attribute__((weak)) hle_child_env_t hle_process_child_env_image(const char *cmdline, int no_window,
                                                                 const char *image) {
    return hle_process_child_env(cmdline, no_window);
}
__attribute__((weak)) int hle_process_neighbor_image(const char *app, const char *cmdline,
                                                     char *host_out, size_t host_n,
                                                     char *image_out, size_t image_n) {
    (void)app; (void)cmdline; (void)host_out; (void)host_n; (void)image_out; (void)image_n; return 0;
}
extern int hle_debug_waiters(void);   /* host_lite.c: count of threads wanting the machine */
extern char **environ;
extern char **environ;
#ifdef __APPLE__
#include <mach-o/dyld.h>   /* _NSGetExecutablePath */
#endif

#define HEAP_ZERO_MEMORY            0x00000008u
#define HEAP_REALLOC_IN_PLACE_ONLY  0x00000010u
#define ERROR_INVALID_HANDLE        6u
#define ERROR_NOT_ENOUGH_MEMORY     8u
#define ERROR_INVALID_PARAMETER    87u
#define ERROR_CALL_NOT_IMPLEMENTED 120u
#define ERROR_ALREADY_EXISTS      183u
#define WAIT_OBJECT_0               0u
#define WAIT_TIMEOUT              258u
#define WAIT_FAILED       0xFFFFFFFFu
#define INFINITE          0xFFFFFFFFu

/* --- error --- */
static __thread uint32_t g_last_error;
void hle_set_last_error(uint32_t code) {
    g_last_error = code;
    hle_exitdiag_last_error(code);          /* no-op unless HLE_EXITDIAG=1 */
}
uint32_t hle_get_last_error(void) { return g_last_error; }
static void k_GetLastError(void)      { RET(g_last_error, 0); }
static void k_SetLastError(void)      { g_last_error = A32(0); RETV(1); }
static void k_OutputDebugStringA(void){ fprintf(stderr, "[guest] %s", ASTR(0) ? ASTR(0) : ""); RETV(1); }

/* --- process --- */
int hle_exe_path(char *out, size_t n) {
#ifdef __EMSCRIPTEN__
    /* no program file: a name in the browser's saved folder (src/web/web.c),
     * so a host keeps its settings beside it as it would beside the program */
    struct stat st;
    if (n < 16) return 0;
    strcpy(out, stat("/opfs/save", &st) == 0 ? "/opfs/save/ra2" : "/save/ra2");
    return 1;
#elif defined(__APPLE__)
    char raw[4096], real[4096];
    uint32_t len = sizeof raw;
    if (!n || _NSGetExecutablePath(raw, &len) != 0 || !realpath(raw, real) || strlen(real) >= n) return 0;
    memcpy(out, real, strlen(real) + 1);
    return 1;
#else
    ssize_t len = n ? readlink("/proc/self/exe", out, n - 1) : -1;
    if (len <= 0) return 0;
    out[len] = 0;
    return 1;
#endif
}
static const char g_default_cmdline[] = "game.exe";
static const char *g_cmdline = g_default_cmdline;
void hle_set_command_line(const char *cmdline) { g_cmdline = cmdline; }

/* Full guest path of the main EXE, exactly what GetModuleFileNameA/W(NULL)
 * returns (the main module's guest path). Used to build the default command
 * line in the Windows form. Returns 0 if unavailable. */
static int hle_main_guest_path(char *out, size_t n) {
    if (!out || !n) return 0;
    out[0] = 0;
    uint32_t buf = hle_va(hle_alloc(n));
    if (!buf) return 0;
    uint32_t r = hle_call_guest(hle_resolve("GetModuleFileNameA"), 3,
                                (uint32_t[]){ 0, buf, (uint32_t)n });
    if (r && r != 0xFFFFFFFFu) {
        const char *p = (const char *)hle_ptr(buf);
        if (p && *p) { snprintf(out, n, "%s", p); hle_free(hle_ptr(buf)); return 1; }
    }
    hle_free(hle_ptr(buf));
    return 0;
}

/* A host may want to close a recording or a window before the process goes. */
void (*hle_on_exit)(int code);
#ifdef __EMSCRIPTEN__
/* From the game's thread (a pthread) only exit() reaches the page: _exit
 * asks the page's thread to quit while it still holds the runtime alive for
 * this one, so nothing happens. */
#define HLE_LEAVE(code) exit(code)
#else
#define HLE_LEAVE(code) _exit(code)
#endif
void hle_exit(int code) {
    static volatile int once;
    if (__sync_lock_test_and_set(&once, 1)) HLE_LEAVE(code);
    if (hle_on_exit) hle_on_exit(code);
    /* Win32 children are independent of their parent: a launcher is expected
     * to exit while the game it started keeps running. Killing every child
     * here would end that game, so the old behavior is opt-in now. */
    if (getenv("HLE_KILL_CHILDREN_ON_EXIT")) hle_process_kill_children();
    fflush(stdout);
    fflush(stderr);
    HLE_LEAVE(code);
}

static void k_GetProcessHeap(void)      { RET(0x00000001u, 0); }        /* every heap is the one heap */
/* The guest keeps the pointer, so it gets a copy in its own memory, made once
 * per command line. */
uint32_t hle_command_line_va(void) {
    static int from_child, built_default;
    if (!from_child) {
        const char *c = getenv("HLE_CHILD_CMDLINE");
        if (c && *c) g_cmdline = c, from_child = 1;
    }
    /* Default command line: Windows passes the EXE path in quotes followed by a
     * space (and the args). Build it once from the main module's guest path so
     * GetCommandLineA/W and __argv/_acmdln agree. A host- or child-provided line
     * (g_cmdline != g_default_cmdline) is left untouched. */
    if (!from_child && !built_default && g_cmdline == g_default_cmdline) {
        static char dbuf[1200];
        char path[1024];
        if (hle_main_guest_path(path, sizeof path) && path[0])
            snprintf(dbuf, sizeof dbuf, "\"%s\" ", path);
        else
            snprintf(dbuf, sizeof dbuf, "%s", g_default_cmdline);
        g_cmdline = dbuf;
        built_default = 1;
    }
    static const char *copied_from;
    static uint32_t va;
    if (copied_from != g_cmdline) va = hle_guest_strdup(g_cmdline), copied_from = g_cmdline;
    return va;
}
static void k_GetCommandLineA(void) { RET(hle_command_line_va(), 0); }
/* The same command line as UTF-16 in guest memory, built once. */
static void k_GetCommandLineW(void) {
    static uint32_t wva;
    if (!wva) {
        const char *a = (const char *)hle_ptr(hle_command_line_va());
        size_t n = a ? strlen(a) : 0;
        uint32_t va = hle_va(hle_alloc((uint32_t)((n + 1) * 2)));
        if (!va) RET(0, 0);
        for (size_t i = 0; i <= n; i++) MEM16(va + (uint32_t)(2 * i)) = (uint16_t)(unsigned char)(a ? a[i] : 0);
        wva = va;
    }
    RET(wva, 0);
}
static void k_GetCurrentProcess(void)   { RET(0xFFFFFFFFu, 0); }        /* pseudo-handle */
static void k_GetCurrentProcessId(void) { RET((uint32_t)getpid(), 0); }
static void k_ExitProcess(void)         { fprintf(stderr, "[win32hle] ExitProcess(%u)\n", A32(0)); hle_exit((int)A32(0)); }
/* ---- CreateProcess for already-translated PE programs -------------------
 * Public Win32 behavior (MSDN): CreateProcess creates a new process; on
 * failure it returns FALSE and GetLastError reports the reason (e.g.
 * ERROR_FILE_NOT_FOUND). PROCESS_INFORMATION receives real handles and ids.
 * WaitForSingleObject on a process handle waits until it exits;
 * GetExitCodeProcess returns STILL_ACTIVE (259) while running or the exit
 * code afterwards; TerminateProcess ends a process; CloseHandle closes handles.
 *
 * HLE extension: if PCRECOMP_CACHE names a directory, a requested .exe basename
 * is looked up there as an already-translated host executable (same name, or
 * same name without .exe). It is started as a real child process via
 * posix_spawn. No Microsoft DLLs, no fake parent/debugger flags. */
#define HLE_H_PROCESS 12  /* free handle type; wait via hle_wait_hook, closer below */
#define STILL_ACTIVE 259u
#define ERROR_FILE_NOT_FOUND 2u
#define STARTF_USESHOWWINDOW 0x00000001u
#define STARTF_USESTDHANDLES 0x00000100u
/* STARTUPINFOA/W is 68 bytes: dwFlags +44, wShowWindow (a WORD) +48, cbReserved2 +50, lpReserved2 +52,
 * hStdInput +56, hStdOutput +60, hStdError +64. wShowWindow only counts with STARTF_USESHOWWINDOW. */
static uint32_t startupinfo_show(uint32_t si) {
    if (!si || MEM32(si) < 50) return 1;                    /* SW_SHOWNORMAL */
    if (!(MEM32(si + 44) & STARTF_USESHOWWINDOW)) return 1;
    return (uint32_t)MEM16(si + 48);
}

typedef struct {
    pid_t pid;
    volatile int done;
    volatile uint32_t exit_code;
    volatile int refcount;
} hle_process_t;

static void process_poll(hle_process_t *p) {
    if (!p || p->done) return;
    int st = 0;
    pid_t r = waitpid(p->pid, &st, WNOHANG);
    if (r == p->pid) {
        p->done = 1;
        if (WIFEXITED(st)) p->exit_code = (uint32_t)(unsigned char)WEXITSTATUS(st);
        else if (WIFSIGNALED(st)) p->exit_code = 128u + (uint32_t)WTERMSIG(st);
        else p->exit_code = 1;
    }
}

static void process_closer(void *obj) {
    hle_process_t *p = (hle_process_t *)obj;
    if (!p) return;
    process_poll(p);
    /* Do not kill: CloseHandle on a process handle does not terminate it. */
    if (p->done) waitpid(p->pid, NULL, WNOHANG); /* reap if possible */
    if (__sync_sub_and_fetch(&p->refcount, 1) <= 0) free(p);
}

static int (*g_prev_wait_hook)(uint32_t h);

static int process_wait_hook(uint32_t h) {
    hle_process_t *p = (hle_process_t *)hle_handle_obj(h, HLE_H_PROCESS);
    if (p) { process_poll(p); return p->done ? 1 : 0; }
    if (g_prev_wait_hook) return g_prev_wait_hook(h);
    return -1;
}

static void process_init(void) {
    static int inited;
    if (inited) return;
    inited = 1;
    hle_handle_set_closer(HLE_H_PROCESS, process_closer);
    g_prev_wait_hook = hle_wait_hook;
    hle_wait_hook = process_wait_hook;
}

static const char *path_basename(const char *p) {
    const char *b = p;
    for (const char *s = p; *s; s++) if (*s == '/' || *s == '\\') b = s + 1;
    return b;
}

static int ieq_ascii(char a, char b) {
    return tolower((unsigned char)a) == tolower((unsigned char)b);
}
static int ends_with_ieq(const char *s, const char *suffix) {
    size_t sl = strlen(s), tl = strlen(suffix);
    if (tl > sl) return 0;
    s += sl - tl;
    for (size_t i = 0; i < tl; i++) if (!ieq_ascii(s[i], suffix[i])) return 0;
    return 1;
}

static int find_translated_exe(const char *app, const char *cmdline, char *out, size_t outsz) {
    const char *cache = getenv("PCRECOMP_CACHE");
    const char *name = (app && *app) ? app : cmdline;
    char tmp[PATH_MAX];
    if (!cache || !*cache || !name || !*name) return 0;
    /* Use application name if present; otherwise first token of command line. */
    if (!app || !*app) {
        const char *c = cmdline;
        while (*c == ' ' || *c == '\t') c++;
        size_t n = 0;
        int q = 0;
        if (*c == '"') { q = 1; c++; }
        while (*c && n + 1 < sizeof tmp) {
            if (q ? *c == '"' : (*c == ' ' || *c == '\t')) break;
            tmp[n++] = *c++;
        }
        tmp[n] = 0;
        name = tmp;
    }
    const char *base = path_basename(name);
    if (!*base) return 0;
    char cand1[PATH_MAX], cand2[PATH_MAX];
    snprintf(cand1, sizeof cand1, "%s/%s", cache, base);
    /* also try without .exe */
    snprintf(cand2, sizeof cand2, "%s/%s", cache, base);
    char *dot = strrchr(cand2, '.');
    if (dot && ends_with_ieq(dot, ".exe")) *dot = 0; else cand2[0] = 0;
    const char *cands[2] = { cand1, cand2[0] ? cand2 : NULL };
    for (int i = 0; i < 2; i++) {
        const char *cpath = cands[i];
        struct stat st;
        if (!cpath) continue;
        if (stat(cpath, &st) == 0 && !S_ISDIR(st.st_mode) && access(cpath, X_OK) == 0) {
            snprintf(out, outsz, "%s", cpath);
            return 1;
        }
    }
    /* case-insensitive directory scan for basename */
    DIR *d = opendir(cache);
    if (d) {
        struct dirent *de;
        char want[NAME_MAX + 1];
        snprintf(want, sizeof want, "%s", base);
        while ((de = readdir(d)) != NULL) {
            if (strcmp(de->d_name, ".") == 0 || strcmp(de->d_name, "..") == 0) continue;
            int match = 1;
            size_t wl = strlen(want), dl = strlen(de->d_name);
            if (wl == dl) {
                for (size_t k = 0; k < wl; k++) if (!ieq_ascii(want[k], de->d_name[k])) { match = 0; break; }
            } else match = 0;
            if (!match && ends_with_ieq(want, ".exe")) {
                size_t wl2 = wl - 4;
                if (dl == wl2) { match = 1; for (size_t k = 0; k < wl2; k++) if (!ieq_ascii(want[k], de->d_name[k])) { match = 0; break; } }
            }
            if (match) {
                snprintf(out, outsz, "%s/%s", cache, de->d_name);
                struct stat st;
                if (stat(out, &st) == 0 && !S_ISDIR(st.st_mode) && access(out, X_OK) == 0) { closedir(d); return 1; }
            }
        }
        closedir(d);
    }
    return 0;
}

/* A translated neighbor's cache records `main<TAB>absolute-host-binary` first,
 * followed by the main EXE's real name with the same path. CreateProcess with
 * no lpApplicationName and no EXE token in lpCommandLine (e.g. just "-flag")
 * means "start the main translated program"; resolve it from that map instead
 * of treating the first flag as an executable name. Returns 0 when there is no
 * such map (the main program itself has none), so callers keep the honest
 * error path. No game-specific names, no guessing from flag text. */
static int find_main_program(char *host, size_t hostsz, char *name, size_t namesz) {
    const char *cache = getenv("PCRECOMP_CACHE");
    if (!cache || !*cache) return 0;
    char map[PATH_MAX];
    snprintf(map, sizeof map, "%s/neighbors.txt", cache);
    FILE *f = fopen(map, "r");
    if (!f) return 0;
    char line[2 * PATH_MAX], mpath[PATH_MAX] = {0};
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        char *p = tab + 1;
        size_t L = strlen(p);
        while (L && (p[L-1] == '\n' || p[L-1] == '\r')) p[--L] = 0;
        int is_main = strlen(line) == 4 && ieq_ascii(line[0], 'm') &&
                      ieq_ascii(line[1], 'a') && ieq_ascii(line[2], 'i') && ieq_ascii(line[3], 'n');
        if (is_main && *p && access(p, X_OK) == 0) {
            snprintf(mpath, sizeof mpath, "%s", p);
            break;
        }
    }
    if (!mpath[0]) { fclose(f); return 0; }
    char mname[NAME_MAX + 1] = {0};
    rewind(f);
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        char *p = tab + 1;
        size_t L = strlen(p);
        while (L && (p[L-1] == '\n' || p[L-1] == '\r')) p[--L] = 0;
        if (!strcmp(p, mpath) && ends_with_ieq(line, ".exe")) {
            snprintf(mname, sizeof mname, "%s", line);
            break;
        }
    }
    fclose(f);
    /* Require the real EXE name too: without it we could start the main host
     * while leaving the child's PCRECOMP_IMAGE at the caller's image. */
    if (!mname[0]) return 0;
    snprintf(host, hostsz, "%s", mpath);
    snprintf(name, namesz, "%s", mname);
    return 1;
}

static void fill_process_info(uint32_t pi_va, uint32_t hproc, uint32_t hthread, uint32_t pid) {
    if (!pi_va) return;
    MEM32(pi_va + 0) = hproc;
    MEM32(pi_va + 4) = hthread;
    MEM32(pi_va + 8) = pid;
    MEM32(pi_va + 12) = pid; /* thread id: use process id for simple child */
}

static int create_process_impl(const char *app, const char *cmdline, uint32_t flags,
                               const char *cwd, uint32_t startup_va, uint32_t pi_va,
                               int inherit, uint32_t show) {
    process_init();
    char exe[PATH_MAX], image[PATH_MAX], nbr_image[PATH_MAX];
    int self = 0, neighbor = 0, resolved = 0;
    /* A separately-translated neighbor (its own cache + dispatch, recorded in
     * neighbors.txt) must win over is_self's "EXE next to the image" case, or
     * the caller's host would load the neighbor PE with the caller's dispatch. */
    if (hle_process_neighbor_image(app, cmdline, exe, sizeof exe,
                                   nbr_image, sizeof nbr_image)) {
        neighbor = 1;
        resolved = 1;
    } else if ((self = hle_process_is_self(app, cmdline, image, sizeof image))) {
        /* Same translated program: re-exec THIS host with the same image and
         * the new guest command line. No basename is trusted as a path. */
        if (!hle_exe_path(exe, sizeof exe) || !*image) {
            fprintf(stderr, "[win32hle] CreateProcess: cannot find this host/image\n");
            g_last_error = ERROR_FILE_NOT_FOUND;
            return 0;
        }
        resolved = 1;
    } else if (find_translated_exe(app, cmdline, exe, sizeof exe)) {
        resolved = 1;
    } else {
        /* No lpApplicationName and no EXE token in lpCommandLine (e.g. a lone
         * "-flag"): the caller left the program implicit. Map it to the main
         * translated program from this cache's neighbors.txt, or to this
         * cache's own host when no map exists. Never reinterpret the flag as
         * an executable name, and never re-run find_translated_exe with the
         * same empty arguments after choosing a path. */
        const char *c = cmdline ? cmdline : "";
        while (*c == ' ' || *c == '\t') c++;
        if (*c == '"') c++;
        int no_name = (!app || !*app) && (!*c || *c == '-' || *c == '/');
        char mhost[PATH_MAX], mname[NAME_MAX + 1];
        if (no_name && find_main_program(mhost, sizeof mhost, mname, sizeof mname)) {
            if (hle_process_neighbor_image(mname, NULL, exe, sizeof exe,
                                           nbr_image, sizeof nbr_image)) {
                neighbor = 1;                 /* main PE next to the caller's PE */
            } else {
                snprintf(exe, sizeof exe, "%s", mhost);
            }
            resolved = 1;
        } else if (no_name) {
            const char *cache = getenv("PCRECOMP_CACHE");
            if (cache && *cache) {
                char cand[PATH_MAX];
                snprintf(cand, sizeof cand, "%s/pcrecomp-game", cache);
                struct stat st;
                if (stat(cand, &st) == 0 && !S_ISDIR(st.st_mode) && access(cand, X_OK) == 0) {
                    snprintf(exe, sizeof exe, "%s", cand);
                    resolved = 1;
                }
            }
        }
    }
    if (!resolved) {
        fprintf(stderr, "[win32hle] CreateProcess(%s, %s): no translated executable in PCRECOMP_CACHE\n",
                app ? app : "", cmdline ? cmdline : "");
        g_last_error = ERROR_FILE_NOT_FOUND;
        return 0;
    }

    /* Build the guest command line (also passed to the child through the
     * environment so GetCommandLineA/W and argv report it there). */
    char *argv_storage = NULL;
    char *argv[64];
    int argc = 0;
    const char *cl = (cmdline && *cmdline) ? cmdline : path_basename(exe);
    argv_storage = strdup(cl ? cl : exe);
    if (!argv_storage) { g_last_error = ERROR_NOT_ENOUGH_MEMORY; return 0; }
    char *p = argv_storage;
    while (*p && argc < 63) {
        while (*p == ' ' || *p == '\t') p++;
        if (!*p) break;
        if (*p == '"') {
            p++; argv[argc++] = p;
            while (*p && *p != '"') p++;
            if (*p) *p++ = 0;
        } else {
            argv[argc++] = p;
            while (*p && *p != ' ' && *p != '\t') p++;
            if (*p) *p++ = 0;
        }
    }
    argv[argc] = NULL;
    if (argc == 0) { argv[0] = (char *)path_basename(exe); argv[1] = NULL; }
    /* The host driver is `host <image.exe>`; a self-child must use that ABI. */
    char *self_argv[3] = { exe, image, NULL };
    char **child_argv = self ? self_argv : argv;

    int no_window = (flags & 0x08000000u) != 0 || show == 0; /* CREATE_NO_WINDOW / SW_HIDE */
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (no_window) {
        /* A background child has neither a console nor a window. */
        for (int fd = 0; fd < 3; fd++) posix_spawn_file_actions_addopen(&fa, fd, "/dev/null", O_RDWR, 0);
    }
    /* STARTUPINFO: cb, reserved, desktop, title, x,y,xsize,ysize,xcount,ycount,fill,flags,show,cbres2,res2,hStdInput,hStdOutput,hStdError */
    if (startup_va && inherit) {
        uint32_t cb = MEM32(startup_va);
        uint32_t start_flags = cb >= 44 ? MEM32(startup_va + 44) : 0;
        if ((start_flags & STARTF_USESTDHANDLES) && cb >= 68) {
            uint32_t hIn = MEM32(startup_va + 56);
            uint32_t hOut = MEM32(startup_va + 60);
            uint32_t hErr = MEM32(startup_va + 64);
            int fdIn = hle_file_fd(hIn), fdOut = hle_file_fd(hOut), fdErr = hle_file_fd(hErr);
            if (hIn == 0x11u) fdIn = 0;
            if (hOut == 0x12u) fdOut = 1;
            if (hErr == 0x13u) fdErr = 2;
            if (fdIn >= 0) posix_spawn_file_actions_adddup2(&fa, fdIn, 0);
            if (fdOut >= 0) posix_spawn_file_actions_adddup2(&fa, fdOut, 1);
            if (fdErr >= 0) posix_spawn_file_actions_adddup2(&fa, fdErr, 2);
        }
    }
    if (cwd && *cwd) posix_spawn_file_actions_addchdir_np(&fa, cwd);

    posix_spawnattr_t attr, *attrp = NULL;
    if (flags & 0x00000004u) {                          /* CREATE_SUSPENDED */
        posix_spawnattr_init(&attr);
#ifdef POSIX_SPAWN_START_SUSPENDED
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_START_SUSPENDED);
        attrp = &attr;
#else
        posix_spawnattr_setflags(&attr, POSIX_SPAWN_STOP);
        attrp = &attr;
#endif
    }
    hle_child_env_t child_env = neighbor
        ? hle_process_child_env_image(cl, no_window, nbr_image)
        : hle_process_child_env(cl, no_window);
    pid_t pid = -1;
    int rc = child_env.envp ? posix_spawn(&pid, exe, &fa, attrp, child_argv, child_env.envp)
                            : EAGAIN;
    if (attrp) posix_spawnattr_destroy(&attr);
    posix_spawn_file_actions_destroy(&fa);
    free(argv_storage);
    hle_process_env_free(&child_env);
    if (rc != 0) {
        fprintf(stderr, "[win32hle] CreateProcess posix_spawn(%s) failed: %s\n", exe, strerror(rc));
        g_last_error = (rc == ENOENT) ? ERROR_FILE_NOT_FOUND : ERROR_INVALID_PARAMETER;
        return 0;
    }
    hle_process_register(pid);

    hle_process_t *proc = (hle_process_t *)calloc(1, sizeof *proc);
    if (!proc) { kill(pid, SIGTERM); g_last_error = ERROR_NOT_ENOUGH_MEMORY; return 0; }
    proc->pid = pid;
    proc->refcount = 2; /* hProcess + hThread share state */
    uint32_t hproc = hle_handle_alloc(HLE_H_PROCESS, proc);
    if (!hproc) { free(proc); kill(pid, SIGTERM); g_last_error = ERROR_NOT_ENOUGH_MEMORY; return 0; }
    uint32_t hthread = hle_handle_alloc(HLE_H_PROCESS, proc);
    if (!hthread) { proc->refcount = 1; hle_handle_close(hproc); kill(pid, SIGTERM); g_last_error = ERROR_NOT_ENOUGH_MEMORY; return 0; }

    fill_process_info(pi_va, hproc, hthread, (uint32_t)pid);
    g_last_error = 0;
    return 1;
}

static void k_TerminateProcess(void) {
    uint32_t h = A32(0);
    if (h == 0xFFFFFFFFu) { fprintf(stderr, "[win32hle] TerminateProcess(self, %u)\n", A32(1)); hle_exit((int)A32(1)); }
    hle_process_t *p = (hle_process_t *)hle_handle_obj(h, HLE_H_PROCESS);
    if (p) {
        process_poll(p);
        if (!p->done) {
            kill(p->pid, SIGTERM);
            usleep(20000);
            process_poll(p);
            if (!p->done) kill(p->pid, SIGKILL);
            int st = 0; waitpid(p->pid, &st, 0);
            p->done = 1;
            p->exit_code = A32(1);
        }
        RET(1, 2);
    }
    g_last_error = ERROR_INVALID_HANDLE;
    RET(0, 2);
}

static void k_FatalAppExitA(void) { fprintf(stderr, "[win32hle] FatalAppExitA: %s\n", ASTR(1) ? ASTR(1) : ""); hle_exit(1); }

static void k_CreateProcessA(void) {
    const char *app = (const char *)APTR(0);
    const char *cmd = (const char *)APTR(1);
    uint32_t flags = A32(5);
    const char *cwd = (const char *)APTR(7);
    uint32_t si = A32(8);
    uint32_t pi = A32(9);
    uint32_t show = startupinfo_show(si);
    RET(create_process_impl(app && A32(0) ? app : NULL, cmd && A32(1) ? cmd : NULL, flags,
                            cwd && A32(7) ? cwd : NULL, si, pi, A32(4) != 0, show) ? 1u : 0u, 10);
}

static uint16_t *wstr_arg(uint32_t va) { return va ? (uint16_t *)hle_ptr(va) : NULL; }
/* UTF-16 -> UTF-8 for the W process entry points. A high+low surrogate pair
 * is one code point and MUST become four UTF-8 bytes; encoding each surrogate
 * separately is CESU-8 and not Unicode (it produced "?" paths in the guest).
 * A lone surrogate becomes U+FFFD; the input is bounded to 64K WCHARs. */
static char *wstr_to_utf8_alloc(const uint16_t *w) {
    if (!w) return NULL;
    size_t n = 0;
    while (n < 65536u && w[n]) n++;
    char *out = (char *)malloc(n * 4u + 1u);
    if (!out) return NULL;
    size_t j = 0;
    for (size_t i = 0; i < n; i++) {
        uint32_t wc = w[i];
        if (wc >= 0xD800u && wc <= 0xDBFFu && i + 1 < n &&
            w[i + 1] >= 0xDC00u && w[i + 1] <= 0xDFFFu)
            wc = 0x10000u + ((wc - 0xD800u) << 10) + (w[i + 1] - 0xDC00u), i++;
        else if (wc >= 0xD800u && wc <= 0xDFFFu) wc = 0xFFFDu;
        if (wc < 0x80u) out[j++] = (char)wc;
        else if (wc < 0x800u) {
            out[j++] = (char)(0xC0u | (wc >> 6));
            out[j++] = (char)(0x80u | (wc & 0x3Fu));
        } else if (wc < 0x10000u) {
            out[j++] = (char)(0xE0u | (wc >> 12));
            out[j++] = (char)(0x80u | ((wc >> 6) & 0x3Fu));
            out[j++] = (char)(0x80u | (wc & 0x3Fu));
        } else {
            out[j++] = (char)(0xF0u | (wc >> 18));
            out[j++] = (char)(0x80u | ((wc >> 12) & 0x3Fu));
            out[j++] = (char)(0x80u | ((wc >> 6) & 0x3Fu));
            out[j++] = (char)(0x80u | (wc & 0x3Fu));
        }
    }
    out[j] = 0;
    return out;
}

static void k_CreateProcessW(void) {
    char *app = wstr_to_utf8_alloc(wstr_arg(A32(0)));
    char *cmd = wstr_to_utf8_alloc(wstr_arg(A32(1)));
    char *cwd = wstr_to_utf8_alloc(wstr_arg(A32(7)));
    uint32_t flags = A32(5);
    uint32_t si = A32(8);
    uint32_t pi = A32(9);
    uint32_t show = startupinfo_show(si);
    uint32_t r = create_process_impl(app, cmd, flags, cwd, si, pi, A32(4) != 0, show) ? 1u : 0u;
    free(app); free(cmd); free(cwd);
    RET(r, 10);
}

static void k_MulDiv(void) {                            /* (a, b, c): a*b/c rounded, -1 on c == 0 */
    int64_t a = (int32_t)A32(0), b = (int32_t)A32(1), c = (int32_t)A32(2);
    if (!c) RET(0xFFFFFFFFu, 3);
    int64_t p = a * b, q = (p >= 0) == (c >= 0) ? (p + (c >= 0 ? c : -c) / 2) / c : (p - (c >= 0 ? c : -c) / 2) / c;
    RET((uint32_t)(int32_t)q, 3);
}
/* FormatMessageA: a message for an error number, which is all a game asks. */
static void k_FormatMessageA(void) {                     /* (flags, source, id, lang, buf, size, args) */
    char text[64];
    snprintf(text, sizeof text, "Error %u.\r\n", A32(2));
    uint32_t n = (uint32_t)strlen(text);
    if (A32(0) & 0x100u) {                               /* FORMAT_MESSAGE_ALLOCATE_BUFFER */
        char *p = (char *)hle_alloc(n + 1);
        memcpy(p, text, n + 1);
        if (A32(4)) MEM32(A32(4)) = hle_va(p);
        RET(n, 7);
    }
    if (!A32(4) || A32(5) <= n) RET(0, 7);
    memcpy(APTR(4), text, n + 1);
    RET(n, 7);
}
static void k_GetExitCodeProcess(void) {
    hle_process_t *p = (hle_process_t *)hle_handle_obj(A32(0), HLE_H_PROCESS);
    if (p) {
        process_poll(p);
        if (A32(1)) MEM32(A32(1)) = p->done ? p->exit_code : STILL_ACTIVE;
        RET(1, 2);
    }
    if (A32(0) == 0xFFFFFFFFu) { if (A32(1)) MEM32(A32(1)) = STILL_ACTIVE; RET(1, 2); }
    if (A32(1)) MEM32(A32(1)) = 0;
    RET(1, 2);
}

static void k_GetProcessId(void) {                      /* (hProcess) -> real host pid */
    uint32_t h = A32(0);
    if (h == 0xFFFFFFFFu) RET((uint32_t)getpid(), 1);
    hle_process_t *p = (hle_process_t *)hle_handle_obj(h, HLE_H_PROCESS);
    if (p) RET((uint32_t)p->pid, 1);
    g_last_error = ERROR_INVALID_HANDLE;
    RET(0u, 1);
}
/* A suspended child is a suspended HOST child. ResumeThread on its handle
 * continues it with SIGCONT (no fake suspend counter). */
static void k_ResumeThreadProcess(void) {               /* (hThread) -> previous count */
    uint32_t h = A32(0);
    hle_process_t *p = (hle_process_t *)hle_handle_obj(h, HLE_H_PROCESS);
    if (p) { hle_process_resume(p->pid); RET(1u, 1); }
    if (hle_handle_obj(h, HLE_H_THREAD)) RET(1u, 1);
    g_last_error = ERROR_INVALID_HANDLE;
    RET(0xFFFFFFFFu, 1);
}
/* SHELLEXECUTEINFO(A/W) fields used here: cbSize 0, fMask 4, hwnd 8, lpVerb 12,
 * lpFile 16, lpParameters 20, lpDirectory 24, nShow 28, hInstApp 32, hProcess 56. */
#define ASTR_VALUE(va) ((const char *)(va ? hle_ptr(va) : ""))
static int shell_execute_impl(uint32_t sei, int wide) {
    if (!sei || MEM32(sei) < 60) { g_last_error = ERROR_INVALID_PARAMETER; return 0; }
    uint32_t vf = MEM32(sei + 16), vp = MEM32(sei + 20), vd = MEM32(sei + 24);
    char *file = wide ? wstr_to_utf8_alloc(wstr_arg(vf)) : (vf ? strdup(ASTR_VALUE(vf)) : NULL);
    char *par  = wide ? wstr_to_utf8_alloc(wstr_arg(vp)) : (vp ? strdup(ASTR_VALUE(vp)) : NULL);
    char *dir  = wide ? wstr_to_utf8_alloc(wstr_arg(vd)) : (vd ? strdup(ASTR_VALUE(vd)) : NULL);
    if (!file || !ends_with_ieq(file, ".exe")) {
        free(file); free(par); free(dir);
        g_last_error = ERROR_FILE_NOT_FOUND;
        return 0;
    }
    size_t n = strlen(file) + (par ? strlen(par) : 0) + 4;
    char *cmd = (char *)malloc(n);
    if (cmd) snprintf(cmd, n, "%s%s%s", file, par && *par ? " " : "", par ? par : "");
    uint32_t *pi = (uint32_t *)hle_alloc(16);            /* guest memory, not the host stack */
    if (!pi) { free(cmd); free(file); free(par); free(dir); g_last_error = ERROR_NOT_ENOUGH_MEMORY; return 0; }
    memset(pi, 0, 16);
    int ok = create_process_impl(file, cmd ? cmd : file, 0, dir, 0, hle_va(pi), 1, MEM32(sei + 28));
    free(cmd); free(file); free(par); free(dir);
    if (ok) {
        MEM32(sei + 32) = 33;                            /* SE_ERR_* success-ish */
        if (MEM32(sei + 4) & 0x40u) MEM32(sei + 56) = pi[0]; /* SEE_MASK_NOCLOSEPROCESS */
    }
    return ok;
}
static void k_ShellExecuteExA(void) { RET(shell_execute_impl(A32(0), 0) ? 1u : 0u, 1); }
static void k_ShellExecuteExW(void) { RET(shell_execute_impl(A32(0), 1) ? 1u : 0u, 1); }

/* Thread ids: small and stable per host thread (pthread_self is a pointer). */
static __thread uint32_t g_tid;
static volatile uint32_t g_next_tid = 0x100;
uint32_t hle_thread_id_new(void) { return __sync_add_and_fetch(&g_next_tid, 4); }
void hle_thread_id_adopt(uint32_t tid) { g_tid = tid; }
uint32_t hle_thread_id(void) {
    if (!g_tid) g_tid = hle_thread_id_new();
    return g_tid;
}
static void k_GetCurrentThreadId(void) { RET(hle_thread_id(), 0); }

/* GetVersion: Windows XP (5.1, build 2600, NT). LOWORD = major|minor<<8,
 * HIWORD = build (NT clears the top bit). */
static void k_GetVersion(void) { RET(5u | (1u << 8) | (2600u << 16), 0); }
static void k_GetVersionExA(void) {                      /* OSVERSIONINFOA: size, major, minor, build, platform, csd[128] */
    uint32_t v = A32(0);
    if (!v) RET(0, 1);
    MEM32(v + 4) = 5, MEM32(v + 8) = 1, MEM32(v + 12) = 2600, MEM32(v + 16) = 2;
    snprintf((char *)hle_ptr(v + 20), 128, "Service Pack 3");
    RET(1, 1);
}

/* --- heap ---
 * One heap (guest_mem.c). Each block carries its size in front (HeapSize and
 * _msize answer from it, and a Local/Global block is the same kind of block). */
#define blk_alloc   hle_heap_alloc
#define blk_free    hle_heap_free
#define blk_realloc hle_heap_realloc
#define blk_ok      hle_heap_ok
#define blk_size    hle_heap_size

static void k_HeapCreate(void)  { RET(0x00000001u, 3); }
static void k_HeapDestroy(void) { RET(1, 1); }
static void k_HeapAlloc(void) {                          /* (hHeap, flags, size) */
    void *p = blk_alloc(A32(2), (A32(1) & HEAP_ZERO_MEMORY) != 0);
    if (!p) g_last_error = ERROR_NOT_ENOUGH_MEMORY;
    RETP(p, 3);
}
static void k_HeapFree(void) { blk_free(APTR(2)); RET(1, 3); }   /* (hHeap, flags, ptr) */
static void k_HeapReAlloc(void) {                        /* (hHeap, flags, ptr, size) */
    uint32_t fl = A32(1), n = A32(3);
    void *u = APTR(2);
    if (fl & HEAP_REALLOC_IN_PLACE_ONLY) {
        if (!blk_ok(u) || n > blk_size(u)) { g_last_error = ERROR_NOT_ENOUGH_MEMORY; RET(0, 4); }
        hle_heap_resize(u, n);
        RETP(u, 4);
    }
    RETP(blk_realloc(u, n, (fl & HEAP_ZERO_MEMORY) != 0), 4);
}
static void k_HeapSize(void)   { void *u = APTR(2); RET(blk_ok(u) ? blk_size(u) : 0xFFFFFFFFu, 3); }
static void k_HeapValidate(void) { RET(1, 3); }
static void k_LocalAlloc(void) { RETP(blk_alloc(A32(1), (A32(0) & 0x40u) != 0), 2); }
static void k_LocalFree(void)  { blk_free(APTR(0)); RET(0, 1); }
static void k_LocalReAlloc(void) { RETP(blk_realloc(APTR(0), A32(1), (A32(2) & 0x40u) != 0), 3); }
static void k_LocalLock(void)  { RETP(APTR(0), 1); }
static void k_LocalUnlock(void){ RET(1, 1); }
static void k_LocalSize(void)  { RET(blk_size(APTR(0)), 1); }
static void k_GlobalAlloc(void) { RETP(blk_alloc(A32(1), (A32(0) & 0x40u) != 0), 2); }
static void k_GlobalFree(void)  { blk_free(APTR(0)); RET(0, 1); }
static void k_GlobalReAlloc(void){ RETP(blk_realloc(APTR(0), A32(1), (A32(2) & 0x40u) != 0), 3); }
static void k_GlobalLock(void)  { RETP(APTR(0), 1); }        /* GMEM_FIXED: the handle is the pointer */
static void k_GlobalUnlock(void){ RET(1, 1); }
static void k_GlobalSize(void)  { RET(blk_size(APTR(0)), 1); }
static void k_GlobalHandle(void){ RET(A32(0), 1); }

/* --- virtual memory ---
 * A reservation is an mmap of the whole range, read-write (pages cost nothing
 * until touched); commit within it hands back the address; decommit drops the
 * pages (they read as zero when committed again); release unmaps the
 * reservation, whose size is remembered here. */
#define MEM_COMMIT   0x1000u
#define MEM_RESERVE  0x2000u
#define MEM_DECOMMIT 0x4000u
#define MEM_RELEASE  0x8000u
#define MAX_REGIONS 1024
static struct { uint32_t base, size; } g_region[MAX_REGIONS];
static pthread_mutex_t g_region_mx = PTHREAD_MUTEX_INITIALIZER;

static int region_of(uint32_t a) {
    for (int i = 0; i < MAX_REGIONS; i++)
        if (g_region[i].size && a >= g_region[i].base && a - g_region[i].base < g_region[i].size) return i;
    return -1;
}

static void k_VirtualAlloc(void) {                       /* (addr, size, type, protect) */
    uint32_t addr = A32(0), size = (A32(1) + 0xFFFu) & ~0xFFFu, type = A32(2);
    if (addr && region_of(addr) >= 0) {                  /* commit inside a reservation */
        RET(addr & ~0xFFFu, 4);
    }
    if (!size) { g_last_error = ERROR_INVALID_PARAMETER; RET(0, 4); }
    uint32_t p = hle_vm_reserve(addr, size);
    if (!p) { g_last_error = ERROR_NOT_ENOUGH_MEMORY; RET(0, 4); }
    pthread_mutex_lock(&g_region_mx);
    for (int i = 0; i < MAX_REGIONS; i++)
        if (!g_region[i].size) { g_region[i].base = p, g_region[i].size = size; break; }
    pthread_mutex_unlock(&g_region_mx);
    (void)type;
    RET(p, 4);
}
static void k_VirtualFree(void) {                        /* (addr, size, type) */
    uint32_t addr = A32(0), size = A32(1), type = A32(2);
    pthread_mutex_lock(&g_region_mx);
    int i = region_of(addr);
    if (i < 0) { pthread_mutex_unlock(&g_region_mx); g_last_error = ERROR_INVALID_PARAMETER; RET(0, 3); }
    if (type & MEM_RELEASE) {
        /* as Windows: only a whole reservation, by its base and size 0. A
         * release of a block inside one (a game freeing a chunk it
         * committed in its own pool) fails there and must fail here, or
         * the whole pool goes with it. */
        if (addr != g_region[i].base || size) { pthread_mutex_unlock(&g_region_mx); g_last_error = ERROR_INVALID_PARAMETER; RET(0, 3); }
        hle_vm_release(g_region[i].base, g_region[i].size);
        g_region[i].size = 0;
    } else if (type & MEM_DECOMMIT) {
        uint32_t a = addr & ~0xFFFu, end = size ? (addr + size + 0xFFFu) & ~0xFFFu : g_region[i].base + g_region[i].size;
        pthread_mutex_unlock(&g_region_mx);
        hle_vm_zero(a, end - a);
    } else {
        pthread_mutex_unlock(&g_region_mx);
    }
    RET(1, 3);
}
static void k_VirtualProtect(void) { if (A32(3)) MEM32(A32(3)) = 0x04u; RET(1, 4); }   /* PAGE_READWRITE before */
static void k_VirtualQuery(void) {                       /* (addr, &MEMORY_BASIC_INFORMATION, len) */
    uint32_t a = A32(0), m = A32(1);
    int i = region_of(a);
    if (!m || A32(2) < 28) RET(0, 3);
    MEM32(m) = a & ~0xFFFu;
    MEM32(m + 4) = i >= 0 ? g_region[i].base : a & ~0xFFFFu;
    MEM32(m + 8) = 0x04u;
    MEM32(m + 12) = i >= 0 ? g_region[i].base + g_region[i].size - (a & ~0xFFFu) : 0x1000u;
    MEM32(m + 16) = MEM_COMMIT, MEM32(m + 20) = 0x04u, MEM32(m + 24) = 0x20000u;
    RET(28, 3);
}
/* Bad pointers: nothing below 64 KB is mapped on either OS; above it the
 * host would have to probe, and a game asks only to be careful. */
static void k_IsBadReadPtr(void)  { RET(A32(0) < 0x10000u && A32(1) ? 1u : 0u, 2); }
static void k_IsBadWritePtr(void) { RET(A32(0) < 0x10000u && A32(1) ? 1u : 0u, 2); }
static void k_IsBadCodePtr(void)  { RET(A32(0) < 0x10000u ? 1u : 0u, 1); }
static void k_FlushInstructionCache(void) { RET(1, 3); }
/* The CRT asks which instruction sets it may use; the lifted code is the
 * same either way, so the oldest paths. */
/* Public Win32 feature ids (processthreadsapi.h): 6 = SSE, 8 = RDTSC,
 * 10 = SSE2, 3 = MMX, 9 = PAE. An unknown id is NOT answered with a false
 * OK; it is logged and reported as absent. */
static void k_IsProcessorFeaturePresent(void) {
    uint32_t f = A32(0);
    int have = f == 3u || f == 6u || f == 8u || f == 9u || f == 10u;
    if (!have) fprintf(stderr, "[win32hle] IsProcessorFeaturePresent(%u): unknown feature\n", f);
    RET(have ? 1u : 0u, 1);
}

/* --- time --- */
/* One monotonic clock for GetTickCount, QueryPerformanceCounter and the HLE's
 * own timing. hle_mono_ns is the cheap host implementation (mach_absolute_time
 * on the Mac, CLOCK_MONOTONIC elsewhere), so a game polling time does not make
 * a syscall per call on the platforms where that is avoidable. */
static uint32_t ticks_ms(void) { return (uint32_t)(hle_mono_ns() / 1000000u); }
uint32_t hle_ticks_ms(void) { return ticks_ms(); }

/* Message and SendMessage waiters sleep on one condition variable; whoever
 * makes their condition true (a posted message, a WM_QUIT, a delivered send,
 * or a waitable object becoming ready) bumps the sequence and broadcasts.
 * This replaces a 200 us / 1 ms poll that took and gave back the machine
 * thousands of times a second while the game idled in its message loop.
 * hle_wait itself still polls: a guest thread handle can become signalled
 * without any signal from this file, so it keeps its own bounded slice. */
static pthread_mutex_t g_wait_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_cond_t  g_wait_cv = PTHREAD_COND_INITIALIZER;
static unsigned        g_wait_seq;
unsigned hle_wait_seq(void) { return __sync_fetch_and_add(&g_wait_seq, 0); }
void hle_wait_signal(void) {
    __sync_fetch_and_add(&g_wait_seq, 1);
    pthread_mutex_lock(&g_wait_mx);
    pthread_cond_broadcast(&g_wait_cv);
    pthread_mutex_unlock(&g_wait_mx);
}
void hle_wait_sleep(unsigned seq) {
    struct timespec ts;
    clock_gettime(CLOCK_REALTIME, &ts);
    ts.tv_nsec += 1000000;                    /* 1 ms cap */
    if (ts.tv_nsec >= 1000000000) ts.tv_sec++, ts.tv_nsec -= 1000000000;
    pthread_mutex_lock(&g_wait_mx);
    if (seq == g_wait_seq) pthread_cond_timedwait(&g_wait_cv, &g_wait_mx, &ts);
    pthread_mutex_unlock(&g_wait_mx);
}
/* A wait that has a signal for every way it can become ready can sleep
 * indefinitely: no clock read, no periodic wakeup. */
void hle_wait_sleep_inf(unsigned seq) {
    pthread_mutex_lock(&g_wait_mx);
    if (seq == g_wait_seq) pthread_cond_wait(&g_wait_cv, &g_wait_mx);
    pthread_mutex_unlock(&g_wait_mx);
}
static void k_GetTickCount(void) { RET(ticks_ms(), 0); }
static void k_QueryPerformanceFrequency(void) { if (A32(0)) MEM32(A32(0)) = 1000000u, MEM32(A32(0) + 4) = 0; RET(1, 1); }
static void k_QueryPerformanceCounter(void) {
    uint64_t us = hle_mono_ns() / 1000u;
    if (A32(0)) MEM32(A32(0)) = (uint32_t)us, MEM32(A32(0) + 4) = (uint32_t)(us >> 32);
    RET(1, 1);
}
/* Sleep gives the machine up for the wait, so another guest thread (a mixer,
 * a timer callback) runs meanwhile. Sleep(0) is a yield. A thread that does
 * nothing but poll with it (Theme Park World's pointer thread: read the
 * mouse, Sleep(0), again) ran flat out, as it did on Windows, where it took
 * every idle cycle, and it wanted the machine back at once, so the game's own
 * thread kept handing it over. From the fourth Sleep(0) in a row, each less
 * than 2 ms after the last, it sleeps a millisecond instead: a thousand polls
 * a second. HLE_SLEEP0=yield keeps every Sleep(0) a yield. */
static void guest_sleep(uint32_t ms) {
    static int yield_only = -1;
    static __thread uint64_t last_us;
    static __thread unsigned run;
    if (!ms) {
        if (yield_only < 0) { const char *e = getenv("HLE_SLEEP0"); yield_only = e && !strcmp(e, "yield"); }
        struct timespec ts;
        clock_gettime(CLOCK_MONOTONIC, &ts);
        uint64_t now = (uint64_t)ts.tv_sec * 1000000u + (uint64_t)ts.tv_nsec / 1000u;
        run = now - last_us < 2000 ? run + 1 : 0;
        last_us = now;
        if (run >= 4 && !yield_only) ms = 1;
    }
    hle_block_begin();
    if (ms) usleep(ms * 1000u); else sched_yield();
    hle_block_end();
}
static void k_Sleep(void) { guest_sleep(A32(0)); RETV(1); }
static void k_SleepEx(void) { guest_sleep(A32(0)); RET(0, 2); }
static void k_SwitchToThread(void) {
    /* TRUE if another thread ran. We only own the guest machine, not the OS
     * scheduler, so yield to any guest waiter; without one, ask the OS once. */
    if (hle_debug_waiters()) { hle_yield(); RET(1, 0); }
    sched_yield();
    RET(0, 0);
}

/* --- strings (KERNEL32's lstr*; the CRT has the rest) --- */
static void k_lstrlenA(void) { char *s = ASTR(0); RET(s ? (uint32_t)strlen(s) : 0u, 1); }
static void k_lstrlenW(void) { const uint16_t *s = (const uint16_t *)APTR(0); uint32_t n = 0; if (s) while (s[n]) n++; RET(n, 1); }
static void k_lstrcpyA(void) { char *d = ASTR(0), *s = ASTR(1); if (d && s) memmove(d, s, strlen(s) + 1); RETP(d, 2); }
static void k_lstrcpynA(void) { char *d = ASTR(0), *s = ASTR(1); int n = (int)A32(2); if (d && s && n > 0) { strncpy(d, s, (size_t)n - 1); d[n - 1] = 0; } RETP(d, 3); }
static void k_lstrcatA(void) { char *d = ASTR(0), *s = ASTR(1); if (d && s) strcat(d, s); RETP(d, 2); }
static void k_lstrcmpA(void) { RET((uint32_t)strcmp(ASTR(0) ? ASTR(0) : "", ASTR(1) ? ASTR(1) : ""), 2); }
static void k_lstrcmpiA(void) { RET((uint32_t)strcasecmp(ASTR(0) ? ASTR(0) : "", ASTR(1) ? ASTR(1) : ""), 2); }

/* STARTUPINFOA is 68 bytes; the CRT reads it early. */
static void k_GetStartupInfoA(void) { uint32_t si = A32(0); if (si) { memset(hle_ptr(si), 0, 68); MEM32(si) = 68; } RETV(1); }

/* --- critical sections ---
 * CRITICAL_SECTION: DebugInfo, LockCount, RecursionCount, OwningThread,
 * LockSemaphore, SpinCount. The guest's own struct holds the state. */
#define CS_REC(cs)   MEM32((cs) + 8)
#define CS_OWNER(cs) MEM32((cs) + 12)
static void k_InitializeCriticalSection(void) { uint32_t cs = A32(0); if (cs) memset(hle_ptr(cs), 0, 24), MEM32(cs + 4) = 0xFFFFFFFFu; RETV(1); }
static void k_DeleteCriticalSection(void) { RETV(1); }
/* Parallel mode (PCRECOMP_PARALLEL=1): the CAS fast path below is racy because
 * the guest OwningThread/RecursionCount are updated with separate 32-bit
 * accesses. Back each guest CRITICAL_SECTION with a real recursive pthread mutex
 * (host-side table keyed by the guest VA). Serial mode keeps the lock-free CAS
 * path unchanged (only one guest thread runs then). */
#define CS_LOCK_TAB 256
typedef struct { uint32_t va; pthread_mutex_t mx; int used; } cs_lock_t;
static cs_lock_t g_cs_locks[CS_LOCK_TAB];
static pthread_mutex_t g_cs_tab_mx = PTHREAD_MUTEX_INITIALIZER;
static pthread_mutex_t *cs_lock_get(uint32_t cs) {
    pthread_mutex_lock(&g_cs_tab_mx);
    for (int i = 0; i < CS_LOCK_TAB; i++)
        if (g_cs_locks[i].used && g_cs_locks[i].va == cs) { pthread_mutex_unlock(&g_cs_tab_mx); return &g_cs_locks[i].mx; }
    for (int i = 0; i < CS_LOCK_TAB; i++)
        if (!g_cs_locks[i].used) {
            pthread_mutexattr_t a; pthread_mutexattr_init(&a);
            pthread_mutexattr_settype(&a, PTHREAD_MUTEX_RECURSIVE);
            pthread_mutex_init(&g_cs_locks[i].mx, &a); pthread_mutexattr_destroy(&a);
            g_cs_locks[i].used = 1; g_cs_locks[i].va = cs;
            pthread_mutex_unlock(&g_cs_tab_mx); return &g_cs_locks[i].mx;
        }
    pthread_mutex_unlock(&g_cs_tab_mx);
    return NULL;                            /* table full: fall back to CAS */
}
void hle_enter_cs(uint32_t cs) {
    uint32_t me = hle_thread_id();
    if (hle_parallel_mode()) {
        pthread_mutex_t *mx = cs_lock_get(cs);
        if (!mx) { fprintf(stderr, "[kernel32] CRITICAL_SECTION lock table full; CS unprotected\n"); return; }
        pthread_mutex_lock(mx);
        CS_REC(cs)++; MEM32(cs + 4)++; MEM32(cs + 12) = me;
        return;
    }
    volatile uint32_t *owner = (volatile uint32_t *)(hle_ptr(cs) + 12);
    for (;;) {
        uint32_t o = MEM32(cs + 12);
        if (!o && __sync_bool_compare_and_swap(owner, 0, me)) break;
        if (o == me) break;
        hle_block_begin();
        sched_yield();
        usleep(50);
        hle_block_end();
    }
    CS_REC(cs)++;
    MEM32(cs + 4)++;
}
void hle_leave_cs(uint32_t cs) {
    if (hle_parallel_mode()) {
        pthread_mutex_t *mx = cs_lock_get(cs);
        MEM32(cs + 4)--;
        if (--CS_REC(cs) == 0) MEM32(cs + 12) = 0;
        if (mx) pthread_mutex_unlock(mx);
        return;
    }
    if (MEM32(cs + 12) != hle_thread_id() || !MEM32(cs + 8)) return;
    MEM32(cs + 4)--;
    if (--MEM32(cs + 8) == 0) MEM32(cs + 12) = 0;
}
static void k_EnterCriticalSection(void) { hle_enter_cs(A32(0)); RETV(1); }
static void k_LeaveCriticalSection(void) { hle_leave_cs(A32(0)); RETV(1); }
static void k_TryEnterCriticalSection(void) {
    uint32_t cs = A32(0), me = hle_thread_id();
    volatile uint32_t *owner = (volatile uint32_t *)(hle_ptr(cs) + 12);
    if (!__sync_bool_compare_and_swap(owner, 0, me)) {
        uint32_t o = MEM32(cs + 12);
        if (o != me) RET(0, 1);
    }
    MEM32(cs + 8)++, MEM32(cs + 4)++;
    RET(1, 1);
}

/* --- Interlocked (on guest memory) --- */
static void k_InterlockedIncrement(void) { RET(__sync_add_and_fetch((volatile uint32_t *)APTR(0), 1u), 1); }
static void k_InterlockedDecrement(void) { RET(__sync_sub_and_fetch((volatile uint32_t *)APTR(0), 1u), 1); }
static void k_InterlockedExchange(void)  { RET(__sync_lock_test_and_set((volatile uint32_t *)APTR(0), A32(1)), 2); }
static void k_InterlockedExchangeAdd(void) { RET(__sync_fetch_and_add((volatile uint32_t *)APTR(0), A32(1)), 2); }
static void k_InterlockedCompareExchange(void) { RET(__sync_val_compare_and_swap((volatile uint32_t *)APTR(0), A32(2), A32(1)), 3); }

/* --- events, mutexes, semaphores, waits --- */
typedef struct { int manual, signaled; } hevent;
typedef struct { uint32_t owner, count; } hmutex;
typedef struct { int32_t count, max; } hsem;
typedef struct { char name[128]; uint32_t h; } named_t;
static named_t g_named[64];
static pthread_mutex_t g_obj_mx = PTHREAD_MUTEX_INITIALIZER;

/* named_find/named_add require the caller to hold g_obj_mx (they are only
 * reached from the Create and Open entry points, which take it once). */
/* A handle number can be closed and given to another object before the next
 * Create/Open by name. Returning that stale number hands the guest an event
 * name that now names a thread or a file; SetEvent silently fails and a wait
 * on it never wakes. On Windows the name either still has a live handle of
 * the right type, or it does not exist. Drop entries whose handle no longer
 * names an object of the expected type, and purge entries on every close. */
static uint32_t named_find(const char *name, int type) {
    uint32_t h = 0;
    for (int i = 0; name && i < 64; i++) if (g_named[i].h && !strcmp(g_named[i].name, name)) {
        if (hle_handle_type(g_named[i].h) == type) { h = g_named[i].h; break; }
        SYNCTRACE("named-stale name=\"%s\" h=0x%x was type=%d now=%d\n",
                  name, g_named[i].h, type, hle_handle_type(g_named[i].h));
        g_named[i].h = 0, g_named[i].name[0] = 0;
    }
    return h;
}
static void named_drop_handle(uint32_t h, int type) {
    (void)type;
    for (int i = 0; i < 64; i++) if (g_named[i].h == h) g_named[i].h = 0, g_named[i].name[0] = 0;
}
__attribute__((constructor)) static void install_named_close_hook(void) {
    hle_on_handle_close = named_drop_handle;
}
static void named_add(const char *name, uint32_t h) {
    for (int i = 0; name && i < 64; i++) if (!g_named[i].h) { snprintf(g_named[i].name, sizeof g_named[i].name, "%s", name); g_named[i].h = h; break; }
}
static void free_obj(void *o) { free(o); }

static void k_CreateEventA(void) {                       /* (sa, manual, initial, name) */
    static int closer;
    if (!closer) hle_handle_set_closer(HLE_H_EVENT, free_obj), closer = 1;
    pthread_mutex_lock(&g_obj_mx);
    uint32_t h = named_find(ASTR(3), HLE_H_EVENT);
    if (h) {
        SYNCTRACE("event-create-name name=\"%s\" -> h=0x%x type=%d gen=%u tid=%u\n",
                  ASTR(3), h, hle_handle_type(h), hle_handle_gen(h), hle_thread_id());
        pthread_mutex_unlock(&g_obj_mx); g_last_error = ERROR_ALREADY_EXISTS; RET(h, 4);
    }
    hevent *e = (hevent *)calloc(1, sizeof *e);
    e->manual = A32(1) != 0, e->signaled = A32(2) != 0;
    h = hle_handle_alloc(HLE_H_EVENT, e);
    named_add(ASTR(3), h);
    pthread_mutex_unlock(&g_obj_mx);
    SYNCTRACE("event-create h=0x%x manual=%u initial=%u name=\"%s\" tid=%u\n",
              h, e->manual, e->signaled, ASTR(3) ? ASTR(3) : "", hle_thread_id());
    g_last_error = 0;
    RET(h, 4);
}
void hle_set_event(uint32_t h) {
    pthread_mutex_lock(&g_obj_mx);
    hevent *e = (hevent *)hle_handle_obj(h, HLE_H_EVENT);
    if (e) e->signaled = 1;
    pthread_mutex_unlock(&g_obj_mx);
    SYNCTRACE("event-set h=0x%x tid=%u obj=%u\n", h, hle_thread_id(), e != NULL);
    hle_wait_signal();
}
static void k_OpenEventA(void) {
    pthread_mutex_lock(&g_obj_mx);
    uint32_t h = named_find(ASTR(2), HLE_H_EVENT);
    pthread_mutex_unlock(&g_obj_mx);
    SYNCTRACE("event-open name=\"%s\" -> h=0x%x type=%d gen=%u tid=%u\n",
              ASTR(2), h, hle_handle_type(h), hle_handle_gen(h), hle_thread_id());
    if (!h) g_last_error = 2;
    RET(h, 3);
}
static int k_trace_on(void) {
    const char *v = getenv("HLE_WAITTRACE");
    if (v && v[0] && v[0] != '0') return 1;
    v = getenv("HLE_TRACE");
    return v && v[0] && v[0] != '0';
}
static void k_SetEvent(void) {
    pthread_mutex_lock(&g_obj_mx);
    hevent *e = (hevent *)hle_handle_obj(A32(0), HLE_H_EVENT);
    if (e) e->signaled = 1;
    pthread_mutex_unlock(&g_obj_mx);
    SYNCTRACE("SetEvent h=0x%x tid=%u obj=%u\n", A32(0), hle_thread_id(), e != NULL);
    if (k_trace_on())
        fprintf(stderr, "[win32hle] SetEvent(0x%08x) tid=%u -> %u\n", A32(0), hle_thread_id(), e ? 1u : 0u);
    hle_wait_signal();
    RET(e ? 1u : 0u, 1);
}
static void k_ResetEvent(void) {
    pthread_mutex_lock(&g_obj_mx);
    hevent *e = (hevent *)hle_handle_obj(A32(0), HLE_H_EVENT);
    if (e) e->signaled = 0;
    pthread_mutex_unlock(&g_obj_mx);
    SYNCTRACE("ResetEvent h=0x%x tid=%u obj=%u\n", A32(0), hle_thread_id(), e != NULL);
    if (k_trace_on())
        fprintf(stderr, "[win32hle] ResetEvent(0x%08x) tid=%u -> %u\n", A32(0), hle_thread_id(), e ? 1u : 0u);
    RET(e ? 1u : 0u, 1);
}
static void k_PulseEvent(void) {
    pthread_mutex_lock(&g_obj_mx);
    hevent *e = (hevent *)hle_handle_obj(A32(0), HLE_H_EVENT);
    if (e) e->signaled = 0;
    pthread_mutex_unlock(&g_obj_mx);
    SYNCTRACE("PulseEvent h=0x%x tid=%u obj=%u\n", A32(0), hle_thread_id(), e != NULL);
    hle_wait_signal();
    RET(e ? 1u : 0u, 1);
}

static void k_CreateMutexA(void) {                       /* (sa, initialOwner, name) */
    static int closer;
    if (!closer) hle_handle_set_closer(HLE_H_MUTEX, free_obj), closer = 1;
    pthread_mutex_lock(&g_obj_mx);
    uint32_t h = named_find(ASTR(2), HLE_H_MUTEX);
    if (h) { pthread_mutex_unlock(&g_obj_mx); g_last_error = ERROR_ALREADY_EXISTS; RET(h, 3); }
    hmutex *m = (hmutex *)calloc(1, sizeof *m);
    if (A32(1)) m->owner = hle_thread_id(), m->count = 1;
    h = hle_handle_alloc(HLE_H_MUTEX, m);
    named_add(ASTR(2), h);
    pthread_mutex_unlock(&g_obj_mx);
    g_last_error = 0;
    RET(h, 3);
}
static void k_OpenMutexA(void) {                         /* (access, inherit, name) */
    pthread_mutex_lock(&g_obj_mx);
    uint32_t h = named_find(ASTR(2), HLE_H_MUTEX);
    pthread_mutex_unlock(&g_obj_mx);
    if (!h) g_last_error = 2;
    RET(h, 3);
}
static void k_ReleaseMutex(void) {
    pthread_mutex_lock(&g_obj_mx);
    hmutex *m = (hmutex *)hle_handle_obj(A32(0), HLE_H_MUTEX);
    if (!m || m->owner != hle_thread_id()) { pthread_mutex_unlock(&g_obj_mx); g_last_error = 288u; RET(0, 1); }   /* ERROR_NOT_OWNER */
    if (--m->count == 0) m->owner = 0;
    pthread_mutex_unlock(&g_obj_mx);
    hle_wait_signal();
    RET(1, 1);
}
static void k_CreateSemaphoreA(void) {                   /* (sa, initial, max, name) */
    hsem *s = (hsem *)calloc(1, sizeof *s);
    s->count = (int32_t)A32(1), s->max = (int32_t)A32(2);
    pthread_mutex_lock(&g_obj_mx);
    uint32_t h = hle_handle_alloc(HLE_H_SEMAPHORE, s);
    pthread_mutex_unlock(&g_obj_mx);
    RET(h, 4);
}
static void k_ReleaseSemaphore(void) {
    pthread_mutex_lock(&g_obj_mx);
    hsem *s = (hsem *)hle_handle_obj(A32(0), HLE_H_SEMAPHORE);
    if (!s) { pthread_mutex_unlock(&g_obj_mx); RET(0, 3); }
    if (A32(2)) MEM32(A32(2)) = (uint32_t)s->count;
    s->count += (int32_t)A32(1);
    if (s->count > s->max) s->count = s->max;
    pthread_mutex_unlock(&g_obj_mx);
    hle_wait_signal();
    RET(1, 3);
}

/* Try to take one object: 1 if it is signalled (and consumed, as its type
 * says), 0 if not, -1 if it is not a waitable handle. */
int (*hle_wait_hook)(uint32_t h);        /* a host's own objects (threads, sockets) */
static int try_take(uint32_t h) {
    if (hle_wait_hook) { int r = hle_wait_hook(h); if (r >= 0) return r; }
    switch (hle_handle_type(h)) {
    case HLE_H_EVENT: {
        pthread_mutex_lock(&g_obj_mx);
        hevent *e = (hevent *)hle_handle_obj(h, HLE_H_EVENT);
        int r = 0;
        if (e && e->signaled) { if (!e->manual) e->signaled = 0; r = 1; }
        pthread_mutex_unlock(&g_obj_mx);
        return r;
    }
    case HLE_H_MUTEX: {
        pthread_mutex_lock(&g_obj_mx);
        hmutex *m = (hmutex *)hle_handle_obj(h, HLE_H_MUTEX);
        int r = 0;
        if (m && (!m->owner || m->owner == hle_thread_id())) { m->owner = hle_thread_id(); m->count++; r = 1; }
        pthread_mutex_unlock(&g_obj_mx);
        return r;
    }
    case HLE_H_SEMAPHORE: {
        pthread_mutex_lock(&g_obj_mx);
        hsem *s = (hsem *)hle_handle_obj(h, HLE_H_SEMAPHORE);
        int r = 0;
        if (s && s->count > 0) { s->count--; r = 1; }
        pthread_mutex_unlock(&g_obj_mx);
        return r;
    }
    case HLE_H_THREAD:
        return hle_thread_done(h);                       /* kernel32_crt.c */
    case HLE_H_FILE:
        return hle_file_signalled(h);                    /* kernel32_ext.c; not consumed */
    default:
        return h == 0xFFFFFFFFu || h == 0xFFFFFFFEu ? 0 : -1;   /* this process/thread: never */
    }
}

/* A handle closed while a thread waits on it (a game that signals its
 * worker's event, then closes it and frees the worker's object, as at exit):
 * on Windows the wait holds the object and wakes signalled; here the closed
 * handle is seen on a later poll, so it counts as signalled then. Invalid on
 * the first poll is invalid. */
/* The number now names another object: the one being waited on was closed. */
static int wait_handle_reused(uint32_t h, uint32_t gen) {
    if (hle_handle_gen(h) == gen) return 0;
    SYNCTRACE("wait-reuse h=0x%x gen=%u now=%u tid=%u\n", h, gen, hle_handle_gen(h), hle_thread_id());
    static int logged;
    if (logged < 16) { logged++; fprintf(stderr, "[win32hle] wait: handle 0x%x was closed and reused during the wait; completing it\n", h); }
    return 1;
}

static uint32_t hle_wait_impl(int n, const uint32_t *h, int all, uint32_t timeout) {
    uint32_t start = ticks_ms();
    uint32_t gen[64];
    for (int i = 0; i < n && i < 64; i++) gen[i] = hle_handle_gen(h[i]);
    for (int first = 1;; first = 0) {
        /* Read the signal sequence before checking: a signal after this
         * point changes it, so the sleep below returns at once. */
        unsigned seq = hle_wait_seq();
        if (all) {
            int ready = 1;
            for (int i = 0; i < n; i++) {
                if (!first && i < 64 && wait_handle_reused(h[i], gen[i])) continue;
                int r = try_take(h[i]);
                if (r < 0 && first) return WAIT_FAILED;
                if (!r) { ready = 0; break; }
            }
            if (ready) return WAIT_OBJECT_0;           /* ponytail: takes as it checks; a partial take is not undone */
        } else {
            for (int i = 0; i < n; i++) {
                if (!first && i < 64 && wait_handle_reused(h[i], gen[i])) return WAIT_OBJECT_0 + (uint32_t)i;
                int r = try_take(h[i]);
                if (r < 0 && first) { g_last_error = ERROR_INVALID_HANDLE; return WAIT_FAILED; }
                if (r) return WAIT_OBJECT_0 + (uint32_t)i;
            }
        }
        if (timeout != INFINITE && ticks_ms() - start >= timeout) return WAIT_TIMEOUT;
        if (timeout == 0) return WAIT_TIMEOUT;
        /* Sleep until a signal (SetEvent, ReleaseMutex, ReleaseSemaphore,
         * I/O completion, thread end) or at most 1 ms. Objects without a
         * signal (a child process ending) are still seen on the next poll.
         * A fixed sleep here made every hand-off between two guest threads
         * cost a full poll interval. */
        hle_block_begin();
        hle_wait_sleep(seq);
        hle_block_end();
    }
}

/* Opt-in entry/return logging. Deliberately outside the poll loop: the
 * game's message pump calls hle_wait with timeout 0 hundreds of times a
 * second, and those must not drown the lifecycle lines. */
static void synctrace_wait_enter(int n, const uint32_t *h, int all, uint32_t timeout) {
    fprintf(stderr, "[sync] wait-enter tid=%u n=%d all=%d timeout=0x%x:",
            hle_thread_id(), n, all, timeout);
    for (int i = 0; i < n && i < 16; i++)
        fprintf(stderr, " 0x%x(t%d,g%u)", h[i], hle_handle_type(h[i]), hle_handle_gen(h[i]));
    fputc('\n', stderr);
    fflush(stderr);
}
uint32_t hle_wait(int n, const uint32_t *h, int all, uint32_t timeout) {
    int trace = hle_synctrace_on && (timeout == INFINITE || timeout >= 100);
    if (trace) synctrace_wait_enter(n, h, all, timeout);
    uint32_t r = hle_wait_impl(n, h, all, timeout);
    if (trace) SYNCTRACE("wait-leave tid=%u r=0x%x\n", hle_thread_id(), r);
    return r;
}
/* HLE_WAITTRACE's wait lines name the object AND the public caller's timeout. A
 * guest that stalls in a wait is otherwise indistinguishable from one that
 * times out politely: the old lines showed neither the full handle set nor
 * whether the wait was bounded. Both are needed to tell a deadlock from a
 * slow load in a trace of a real program. */
static const char *wait_result_name(uint32_t r) {
    return r < 258u ? "WAIT_OBJECT_0" : r == 258u ? "WAIT_TIMEOUT" : "WAIT_OTHER";
}
static void k_WaitForSingleObject(void) {
    uint32_t h = A32(0), timeout = A32(1), r = hle_wait(1, &h, 0, timeout);
    if (k_trace_on())
        fprintf(stderr, "[win32hle] WaitForSingleObject(0x%08x, timeout=%s) -> %s (0x%x)\n",
                h, timeout == INFINITE ? "INFINITE" : "finite", wait_result_name(r), r);
    RET(r, 2);
}
static void k_WaitForSingleObjectEx(void) {
    uint32_t h = A32(0), timeout = A32(1), r = hle_wait(1, &h, 0, timeout);
    if (k_trace_on())
        fprintf(stderr, "[win32hle] WaitForSingleObjectEx(0x%08x, timeout=%s) -> %s (0x%x)\n",
                h, timeout == INFINITE ? "INFINITE" : "finite", wait_result_name(r), r);
    RET(r, 3);
}
static void k_WaitForMultipleObjects(void) {             /* (n, handles, all, timeout) */
    uint32_t n = A32(0), hs[64];
    if (n > 64) n = 64;
    for (uint32_t i = 0; i < n; i++) hs[i] = MEM32(A32(1) + 4 * i);
    uint32_t timeout = A32(3);
    uint32_t r = hle_wait((int)n, hs, A32(2) != 0, timeout);
    if (k_trace_on()) {
        fprintf(stderr, "[win32hle] WaitForMultipleObjects(n=%u, handles=[", n);
        for (uint32_t i = 0; i < n; i++)
            fprintf(stderr, "%s0x%08x", i ? " " : "", hs[i]);
        fprintf(stderr, "], all=%u, timeout=%s) -> %s (0x%x)\n",
                A32(2) != 0 ? 1u : 0u, timeout == INFINITE ? "INFINITE" : "finite",
                wait_result_name(r), r);
    }
    RET(r, 4);
}

/* --- thread-local storage: per host thread --- */
#define TLS_SLOTS 64
static __thread uint32_t g_tls[TLS_SLOTS];
static uint8_t g_tls_used[TLS_SLOTS];
static pthread_mutex_t g_tls_mx = PTHREAD_MUTEX_INITIALIZER;
static void k_TlsAlloc(void) {
    pthread_mutex_lock(&g_tls_mx);
    for (int i = 0; i < TLS_SLOTS; i++) if (!g_tls_used[i]) { g_tls_used[i] = 1; pthread_mutex_unlock(&g_tls_mx); RET((uint32_t)i, 0); }
    pthread_mutex_unlock(&g_tls_mx);
    RET(0xFFFFFFFFu, 0);
}
static void k_TlsFree(void) { uint32_t i = A32(0); if (i < TLS_SLOTS) { pthread_mutex_lock(&g_tls_mx); g_tls_used[i] = 0; pthread_mutex_unlock(&g_tls_mx); } RET(1, 1); }
static void k_TlsGetValue(void) { uint32_t i = A32(0); g_last_error = 0; RET(i < TLS_SLOTS ? g_tls[i] : 0u, 1); }
static void k_TlsSetValue(void) { uint32_t i = A32(0); if (i < TLS_SLOTS) g_tls[i] = A32(1); RET(i < TLS_SLOTS ? 1u : 0u, 2); }

/* --- the console, serial ports, devices: a game links them, a host has none --- */
static void k_ret1_0(void) { RET(1, 0); }
static void k_ret1_1(void) { RET(1, 1); }
static void k_ret1_2(void) { RET(1, 2); }
static void k_fail_1(void) { g_last_error = ERROR_INVALID_HANDLE; RET(0, 1); }
static void k_fail_2(void) { g_last_error = ERROR_INVALID_HANDLE; RET(0, 2); }
static void k_fail_3(void) { g_last_error = ERROR_INVALID_HANDLE; RET(0, 3); }
static void k_fail_4(void) { g_last_error = ERROR_INVALID_HANDLE; RET(0, 4); }
static void k_fail_8(void) { g_last_error = ERROR_INVALID_HANDLE; RET(0, 8); }
static void k_GetConsoleMode(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(0, 2); }
static void k_GetNumberOfConsoleInputEvents(void) { if (A32(1)) MEM32(A32(1)) = 0; RET(0, 2); }
static void k_WriteConsoleA(void) {                      /* (h, buf, n, &written, reserved) */
    fwrite(APTR(1), 1, A32(2), stderr);
    if (A32(3)) MEM32(A32(3)) = A32(2);
    RET(1, 5);
}
/* Minimal console support (public Win32 semantics): the wide startup-info and
 * console-code-page queries a GUI launcher makes at startup, and WriteConsoleW.
 * STARTUPINFOW has the same 68-byte layout as STARTUPINFOA. */
/* STARTUPINFOW has the same 68-byte layout as STARTUPINFOA (its strings are
 * separate UTF-16 buffers). Fill cb and the three standard handles from the
 * real GetStdHandle answers; an empty struct with zero handles was a false OK. */
static void k_GetStartupInfoW(void) {
    uint32_t si = A32(0);
    if (!si) RETV(1);
    memset(hle_ptr(si), 0, 68);
    MEM32(si) = 68;                              /* sizeof(STARTUPINFOW) on x86 */
    uint32_t gsh = hle_resolve("GetStdHandle");
    if (gsh) {
        MEM32(si + 56) = hle_call_guest(gsh, 1, (uint32_t[]){ 0xFFFFFFF6u });
        MEM32(si + 60) = hle_call_guest(gsh, 1, (uint32_t[]){ 0xFFFFFFF5u });
        MEM32(si + 64) = hle_call_guest(gsh, 1, (uint32_t[]){ 0xFFFFFFF4u });
    }
    RETV(1);
}
static void k_GetConsoleCP(void) { RET(437, 1); }        /* default US console input CP */
static void k_GetConsoleOutputCP(void) { RET(437, 1); }  /* default US console output CP */
static void k_WriteConsoleW(void) {                      /* (h, buf, n, &written, reserved) */
    const uint16_t *w = (const uint16_t *)APTR(1);
    uint32_t n = A32(2);
    for (uint32_t i = 0; i < n; i++) fputc(w[i] ? (int)(w[i] & 0xff) : '?', stderr);
    if (A32(3)) MEM32(A32(3)) = n;
    RET(1, 5);
}

/* Atoms: MFC interns its window-class names as global atoms very early in
 * startup. A small intern table numbered from 0xC000 (the Win32 app-atom
 * range); global and local atoms share it, which is all a single guest sees. */
#define ATOM_BASE 0xC000u
static struct { char *s; } g_atoms[1024];
static int g_atom_n;
static pthread_mutex_t g_atom_mx = PTHREAD_MUTEX_INITIALIZER;
static uint32_t atom_intern(const char *s) {
    if (!s) return 0;
    pthread_mutex_lock(&g_atom_mx);
    for (int i = 0; i < g_atom_n; i++) if (!strcmp(g_atoms[i].s, s)) { pthread_mutex_unlock(&g_atom_mx); return ATOM_BASE + (uint32_t)i; }
    if (g_atom_n >= 1024) { pthread_mutex_unlock(&g_atom_mx); return 0; }
    g_atoms[g_atom_n].s = strdup(s);
    uint32_t r = ATOM_BASE + (uint32_t)g_atom_n++;
    pthread_mutex_unlock(&g_atom_mx);
    return r;
}
static const char *atom_name(uint32_t a) {
    uint32_t i = a - ATOM_BASE;
    if (a < ATOM_BASE || (int)i >= g_atom_n) return NULL;
    return g_atoms[i].s;
}
static void k_GlobalAddAtomA(void)  { RET(atom_intern(ASTR(0)), 1); }
static void k_GlobalFindAtomA(void) {
    const char *s = ASTR(0);
    if (s) { pthread_mutex_lock(&g_atom_mx); for (int i = 0; i < g_atom_n; i++) if (!strcmp(g_atoms[i].s, s)) { pthread_mutex_unlock(&g_atom_mx); RET(ATOM_BASE + (uint32_t)i, 1); } pthread_mutex_unlock(&g_atom_mx); }
    RET(0, 1);
}
static void k_GlobalDeleteAtom(void) { RET(0, 1); }   /* kept interned; refcount ignored */
static void k_GlobalGetAtomNameA(void) {              /* (atom, buf, size) */
    const char *n = atom_name(A32(0)); char *buf = ASTR(1); uint32_t sz = A32(2);
    if (buf && sz) { if (n) { strncpy(buf, n, sz - 1); buf[sz - 1] = 0; } else buf[0] = 0; }
    RET(n && buf ? (uint32_t)strlen(buf) : 0u, 3);
}

/* What a statically linked MFC asks on its way up, answered as Windows does
 * for a single process with nothing to share: the version the process was
 * built for (4.0, which keeps MFC on its Windows 95 paths), no flags on a
 * global block, a duplicate that is the same handle, and file locks that
 * always succeed. */
static void k_GetProcessVersion(void) { RET(0x00040000u, 1); }
static void k_GlobalFlags(void)       { RET(0, 1); }
static void k_DuplicateHandle(void) {        /* (srcProc, src, dstProc, &dst, access, inherit, options) */
    if (A32(3)) MEM32(A32(3)) = A32(1);
    RET(1, 7);
}
/* LockFile/UnlockFile lock a real byte range of the guest file (public Win32
 * contract). fcntl locks are per process on POSIX; the call succeeds only if
 * the kernel actually accepted the region. An invalid handle or a failed
 * fcntl is reported as FALSE with a real last error. */
#define ERROR_LOCK_VIOLATION 33u
static int lock_range(int unlock) {
    uint32_t h = A32(0), lo = A32(1), hi = A32(2), nlo = A32(3), nhi = A32(4);
    int fd = hle_file_fd(h);
    if (fd < 0) {
        fprintf(stderr, "[win32hle] %s: invalid handle 0x%08X\n", unlock ? "UnlockFile" : "LockFile", h);
        g_last_error = ERROR_INVALID_HANDLE;
        return 0;
    }
    struct flock fl;
    memset(&fl, 0, sizeof fl);
    fl.l_type = unlock ? F_UNLCK : F_WRLCK;
    fl.l_whence = SEEK_SET;
    fl.l_start = (off_t)(((uint64_t)hi << 32) | lo);
    fl.l_len   = (off_t)(((uint64_t)nhi << 32) | nlo);
    if (fcntl(fd, F_SETLK, &fl) < 0) {
        fprintf(stderr, "[win32hle] %s: fcntl failed: %s\n", unlock ? "UnlockFile" : "LockFile", strerror(errno));
        g_last_error = ERROR_LOCK_VIOLATION;
        return 0;
    }
    g_last_error = 0;
    return 1;
}
static void k_LockFile(void)   { RET(lock_range(0), 5); }
static void k_UnlockFile(void) { RET(lock_range(1), 5); }

const win32hle_shim win32hle_kernel32[] = {
    { "GetProcessVersion",  k_GetProcessVersion },
    { "GlobalFlags",        k_GlobalFlags },
    { "DuplicateHandle",    k_DuplicateHandle },
    { "LockFile",           k_LockFile },
    { "UnlockFile",         k_UnlockFile },
    { "GlobalAddAtomA",     k_GlobalAddAtomA },
    { "GlobalFindAtomA",    k_GlobalFindAtomA },
    { "GlobalDeleteAtom",   k_GlobalDeleteAtom },
    { "GlobalGetAtomNameA", k_GlobalGetAtomNameA },
    { "GetProcessHeap",     k_GetProcessHeap },
    { "GetCommandLineA",    k_GetCommandLineA },
    { "GetCommandLineW",    k_GetCommandLineW },
    { "GetCurrentProcess",  k_GetCurrentProcess },
    { "GetCurrentProcessId",k_GetCurrentProcessId },
    { "GetCurrentThreadId", k_GetCurrentThreadId },
    { "ExitProcess",        k_ExitProcess },
    { "TerminateProcess",   k_TerminateProcess },
    { "FatalAppExitA",      k_FatalAppExitA },
    { "CreateProcessA",     k_CreateProcessA },
    { "CreateProcessW",     k_CreateProcessW },
    { "GetProcessId",       k_GetProcessId },
    { "ResumeThread",       k_ResumeThreadProcess },
    { "ShellExecuteExA",    k_ShellExecuteExA },
    { "ShellExecuteExW",    k_ShellExecuteExW },
    { "GetExitCodeProcess", k_GetExitCodeProcess },
    { "MulDiv",             k_MulDiv },
    { "FormatMessageA",     k_FormatMessageA },
    { "OpenEventA",         k_OpenEventA },
    { "GetVersion",         k_GetVersion },
    { "GetVersionExA",      k_GetVersionExA },
    { "HeapCreate",         k_HeapCreate },
    { "HeapDestroy",        k_HeapDestroy },
    { "HeapAlloc",          k_HeapAlloc },
    { "HeapFree",           k_HeapFree },
    { "HeapReAlloc",        k_HeapReAlloc },
    { "HeapSize",           k_HeapSize },
    { "HeapValidate",       k_HeapValidate },
    { "LocalAlloc",         k_LocalAlloc },
    { "LocalFree",          k_LocalFree },
    { "LocalReAlloc",       k_LocalReAlloc },
    { "LocalLock",          k_LocalLock },
    { "LocalUnlock",        k_LocalUnlock },
    { "LocalSize",          k_LocalSize },
    { "GlobalAlloc",        k_GlobalAlloc },
    { "GlobalFree",         k_GlobalFree },
    { "GlobalReAlloc",      k_GlobalReAlloc },
    { "GlobalLock",         k_GlobalLock },
    { "GlobalUnlock",       k_GlobalUnlock },
    { "GlobalSize",         k_GlobalSize },
    { "GlobalHandle",       k_GlobalHandle },
    { "VirtualAlloc",       k_VirtualAlloc },
    { "VirtualFree",        k_VirtualFree },
    { "VirtualProtect",     k_VirtualProtect },
    { "VirtualQuery",       k_VirtualQuery },
    { "IsBadReadPtr",       k_IsBadReadPtr },
    { "IsBadWritePtr",      k_IsBadWritePtr },
    { "IsBadCodePtr",       k_IsBadCodePtr },
    { "FlushInstructionCache", k_FlushInstructionCache },
    { "IsProcessorFeaturePresent", k_IsProcessorFeaturePresent },
    { "GetTickCount",       k_GetTickCount },
    { "QueryPerformanceFrequency", k_QueryPerformanceFrequency },
    { "QueryPerformanceCounter",   k_QueryPerformanceCounter },
    { "Sleep",              k_Sleep },
    { "SleepEx",            k_SleepEx },
    { "SwitchToThread",     k_SwitchToThread },
    { "GetLastError",       k_GetLastError },
    { "SetLastError",       k_SetLastError },
    { "OutputDebugStringA", k_OutputDebugStringA },
    { "lstrlenA",           k_lstrlenA },
    { "lstrlenW",           k_lstrlenW },
    { "lstrcpyA",           k_lstrcpyA },
    { "lstrcpynA",          k_lstrcpynA },
    { "lstrcatA",           k_lstrcatA },
    { "lstrcmpA",           k_lstrcmpA },
    { "lstrcmpiA",          k_lstrcmpiA },
    { "GetStartupInfoA",    k_GetStartupInfoA },
    { "GetStartupInfoW",    k_GetStartupInfoW },
    { "GetConsoleCP",       k_GetConsoleCP },
    { "GetConsoleOutputCP", k_GetConsoleOutputCP },
    { "WriteConsoleW",      k_WriteConsoleW },
    { "InitializeCriticalSection", k_InitializeCriticalSection },
    { "DeleteCriticalSection",     k_DeleteCriticalSection },
    { "EnterCriticalSection",      k_EnterCriticalSection },
    { "LeaveCriticalSection",      k_LeaveCriticalSection },
    { "TryEnterCriticalSection",   k_TryEnterCriticalSection },
    { "InterlockedIncrement",      k_InterlockedIncrement },
    { "InterlockedDecrement",      k_InterlockedDecrement },
    { "InterlockedExchange",       k_InterlockedExchange },
    { "InterlockedExchangeAdd",    k_InterlockedExchangeAdd },
    { "InterlockedCompareExchange",k_InterlockedCompareExchange },
    { "CreateEventA",       k_CreateEventA },
    { "SetEvent",           k_SetEvent },
    { "ResetEvent",         k_ResetEvent },
    { "PulseEvent",         k_PulseEvent },
    { "CreateMutexA",       k_CreateMutexA },
    { "OpenMutexA",         k_OpenMutexA },
    { "ReleaseMutex",       k_ReleaseMutex },
    { "CreateSemaphoreA",   k_CreateSemaphoreA },
    { "ReleaseSemaphore",   k_ReleaseSemaphore },
    { "WaitForSingleObject",   k_WaitForSingleObject },
    { "WaitForSingleObjectEx", k_WaitForSingleObjectEx },
    { "WaitForMultipleObjects", k_WaitForMultipleObjects },
    { "TlsAlloc",           k_TlsAlloc },
    { "TlsFree",            k_TlsFree },
    { "TlsGetValue",        k_TlsGetValue },
    { "TlsSetValue",        k_TlsSetValue },
    { "AllocConsole",       k_ret1_0 },
    { "FreeConsole",        k_ret1_0 },
    { "GetConsoleMode",     k_GetConsoleMode },
    { "SetConsoleMode",     k_ret1_2 },
    { "SetConsoleCtrlHandler", k_ret1_2 },
    { "GetNumberOfConsoleInputEvents", k_GetNumberOfConsoleInputEvents },
    { "PeekConsoleInputA",  k_fail_4 },
    { "ReadConsoleInputA",  k_fail_4 },
    { "WriteConsoleA",      k_WriteConsoleA },
    { "SetupComm",          k_fail_3 },
    { "PurgeComm",          k_fail_2 },
    { "ClearCommBreak",     k_fail_1 },
    { "SetCommBreak",       k_fail_1 },
    { "ClearCommError",     k_fail_3 },
    { "EscapeCommFunction", k_fail_2 },
    { "GetCommMask",        k_fail_2 },
    { "GetCommModemStatus", k_fail_2 },
    { "GetCommState",       k_fail_2 },
    { "SetCommState",       k_fail_2 },
    { "SetCommTimeouts",    k_fail_2 },
    { "DeviceIoControl",    k_fail_8 },
    { "GetOverlappedResult",k_fail_4 },
    { "SetPriorityClass",   k_ret1_2 },
    { "SetErrorMode",       k_ret1_1 },
    { 0, 0 }
};
