/*
 * hle_process.c - real child processes for translated guest programs.
 *
 * A guest program that calls CreateProcess on its own EXE (or another EXE in
 * its folder) starts a SECOND host process of the same translated program.
 * The child gets its own PID/address space, the guest command line through
 * HLE_CHILD_CMDLINE, its parent's real host PID through HLE_PARENT_PID, and
 * it exits when that parent goes away. Everything is observed host state:
 * no fake debugger flags, no invented PIDs, no game-specific content.
 */
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>
#include <signal.h>
#include <pthread.h>
#include <errno.h>
#include <fcntl.h>
#include <spawn.h>
#include <limits.h>
#include <sys/stat.h>
#include "win32hle.h"
#include "hle_process.h"

extern char **environ;

#define MAX_CHILDREN 64
static pid_t g_children[MAX_CHILDREN];
static pthread_mutex_t g_mx = PTHREAD_MUTEX_INITIALIZER;
static char g_image_buf[PATH_MAX];

void hle_process_register(pid_t pid) {
    if (pid <= 0) return;
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (g_children[i] == pid) { pthread_mutex_unlock(&g_mx); return; }
    for (int i = 0; i < MAX_CHILDREN; i++)
        if (!g_children[i]) { g_children[i] = pid; break; }
    pthread_mutex_unlock(&g_mx);
}
void hle_process_unregister(pid_t pid) {
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < MAX_CHILDREN; i++) if (g_children[i] == pid) g_children[i] = 0;
    pthread_mutex_unlock(&g_mx);
}
/* Called by hle_exit: no orphaned child may keep running after the parent. */
void hle_process_kill_children(void) {
    pthread_mutex_lock(&g_mx);
    for (int i = 0; i < MAX_CHILDREN; i++) {
        pid_t p = g_children[i];
        g_children[i] = 0;
        if (p > 0 && kill(p, 0) == 0) {
            kill(p, SIGTERM);
            usleep(20000);
            if (kill(p, 0) == 0) kill(p, SIGKILL);
            int st = 0; waitpid(p, &st, WNOHANG);
        }
    }
    pthread_mutex_unlock(&g_mx);
}
/* CREATE_SUSPENDED is handed to the guest as a suspended host child; the
 * public ResumeThread shim on a process handle continues it. */
void hle_process_resume(pid_t pid) { if (pid > 0) kill(pid, SIGCONT); }

/* The image path the host was started with (argv[1]), without relying on
 * host.c: _NSGetArgv on macOS, /proc/self/cmdline on Linux. */
static const char *image_from_argv(void) {
#if defined(__APPLE__)
    extern int *_NSGetArgc(void);
    extern char ***_NSGetArgv(void);
    int argc = *_NSGetArgc();
    char **argv = *_NSGetArgv();
    return argc > 1 && argv[1] && *argv[1] ? argv[1] : NULL;
#else
    static char buf[PATH_MAX];
    FILE *f = fopen("/proc/self/cmdline", "rb");
    if (!f) return NULL;
    size_t n = 0, first = 0;
    while (n + 1 < sizeof buf) {
        int c = fgetc(f);
        if (c == EOF) break;
        if (!first) { if (c) first = 1; continue; }   /* skip argv[0] */
        if (!c) break;
        buf[n++] = (char)c;
    }
    fclose(f);
    buf[n] = 0;
    return n ? buf : NULL;
#endif
}
void hle_process_image_path(char *out, size_t n) {
    out[0] = 0;
    const char *p = getenv("PCRECOMP_IMAGE");
    if (!p || !*p) p = image_from_argv();
    if (p && *p && strlen(p) < n) snprintf(out, n, "%s", p);
}
static const char *base(const char *p) {
    const char *b = p;
    for (const char *s = p; s && *s; s++) if (*s == '/' || *s == '\\') b = s + 1;
    return b;
}
static int ieq(char a, char b) {
    char x = a >= 'A' && a <= 'Z' ? (char)(a + 32) : a;
    char y = b >= 'A' && b <= 'Z' ? (char)(b + 32) : b;
    return x == y;
}
static int same_name(const char *a, const char *b) {
    if (!a || !b) return 0;
    for (; *a && *b; a++, b++) if (!ieq(*a, *b)) return 0;
    return !*a && !*b;
}
static const char *exe_token(const char *app, const char *cmdline, char *buf, size_t nbuf) {
    const char *name = (app && *app) ? app : cmdline;
    if (!app || !*app) {
        const char *c = cmdline ? cmdline : "";
        while (*c == ' ' || *c == '\t') c++;
        size_t k = 0;
        if (*c == '"') { c++; while (*c && *c != '"' && k + 1 < nbuf) buf[k++] = *c++; }
        else while (*c && *c != ' ' && *c != '\t' && k + 1 < nbuf) buf[k++] = *c++;
        buf[k] = 0;
        name = buf;
    }
    return name;
}
/* 1 = this is our own translated program (use the current host + image),
 * 0 = a different, possibly cached program. */
int hle_process_is_self(const char *app, const char *cmdline, char *image_out, size_t n) {
    char tok[PATH_MAX], img[PATH_MAX], host[PATH_MAX];
    const char *name = exe_token(app, cmdline, tok, sizeof tok);
    hle_process_image_path(img, sizeof img);
    hle_exe_path(host, sizeof host);
    if (!name || !*name) return 0;
    const char *nb = base(name);
    if (same_name(nb, base(img)) || same_name(nb, base(host))) {
        if (image_out && n && img[0]) snprintf(image_out, n, "%s", img);
        return 1;
    }
    /* Another EXE next to the running image: stat it, no path guessing. */
    if (img[0]) {
        const char *bs = strrchr(img, '/');
        if (!bs) bs = strrchr(img, '\\');
        if (bs) {
            char cand[PATH_MAX];
            size_t dirlen = (size_t)(bs - img);
            if (dirlen < sizeof cand - 1) {
                memcpy(cand, img, dirlen);
                snprintf(cand + dirlen, sizeof cand - dirlen, "/%s", nb);
                struct stat st;
                if (stat(cand, &st) == 0 && !S_ISDIR(st.st_mode)) {
                    if (image_out && n) snprintf(image_out, n, "%s", cand);
                    return 1;
                }
            }
        }
    }
    return 0;
}

/* A separately-translated neighbor EXE (e.g. a launcher next to the game) is
 * lifted by the starter into its OWN sha256 cache, and the starter records
 * basename<TAB>host-binary in <PCRECOMP_CACHE>/neighbors.txt. Resolve the host
 * binary to exec and the neighbor's real PE (next to the running image) for
 * PCRECOMP_IMAGE, so the second host runs THIS image, not the caller's. Weak
 * fallback (0) when the program has no such translated neighbor. */
int hle_process_neighbor_image(const char *app, const char *cmdline,
                               char *host_out, size_t host_n,
                               char *image_out, size_t image_n) {
    if (host_out && host_n) host_out[0] = 0;
    if (image_out && image_n) image_out[0] = 0;
    const char *cache = getenv("PCRECOMP_CACHE");
    char tok[PATH_MAX];
    const char *name = exe_token(app, cmdline, tok, sizeof tok);
    if (!cache || !*cache || !name || !*name) return 0;
    const char *nb = base(name);
    if (!nb || !*nb) return 0;
    char map[PATH_MAX];
    snprintf(map, sizeof map, "%s/neighbors.txt", cache);
    FILE *f = fopen(map, "r");
    if (!f) return 0;
    char line[2 * PATH_MAX];
    int found = 0;
    while (fgets(line, sizeof line, f)) {
        char *tab = strchr(line, '\t');
        if (!tab) continue;
        *tab = 0;
        char *p = tab + 1;
        size_t L = strlen(p);
        while (L && (p[L-1] == '\n' || p[L-1] == '\r')) p[--L] = 0;
        if (same_name(nb, line) && p[0] && access(p, X_OK) == 0) {
            if (host_out && host_n) snprintf(host_out, host_n, "%s", p);
            found = 1;
            break;
        }
    }
    fclose(f);
    if (!found) return 0;
    /* The neighbor's real PE sits in the running image's directory. */
    char img[PATH_MAX];
    hle_process_image_path(img, sizeof img);
    if (image_out && image_n) {
        const char *bs = img[0] ? strrchr(img, '/') : NULL;
        if (!bs && img[0]) bs = strrchr(img, '\\');
        if (bs && (size_t)(bs - img) + 1 + strlen(nb) < image_n) {
            size_t dirlen = (size_t)(bs - img);
            memcpy(image_out, img, dirlen);
            image_out[dirlen] = '/';
            snprintf(image_out + dirlen + 1, image_n - dirlen - 1, "%s", nb);
        } else {
            snprintf(image_out, image_n, "%s", nb);
        }
    }
    return 1;
}

int hle_process_start_neighbor(const char *app, const char *cmdline,
                               int no_window, pid_t *pid_out) {
    char host[PATH_MAX], image[PATH_MAX];
    if (!hle_process_neighbor_image(app, cmdline, host, sizeof host,
                                    image, sizeof image)) return 0;
    char tok[PATH_MAX];
    const char *name = exe_token(app, cmdline, tok, sizeof tok);
    /* The host driver takes argv[1] as the image, but PCRECOMP_IMAGE in the
     * child environment is authoritative (generic_main.c and main.o both use
     * it). Keep argv[0] the guest-visible EXE name, like CreateProcess does. */
    char *argv[3] = { (char *)(name && *name ? base(name) : host), NULL, NULL };
    hle_child_env_t env = hle_process_child_env_image(
        cmdline && *cmdline ? cmdline : (name ? name : ""), no_window, image);
    if (!env.envp) return 0;
    /* ShellExecute does not tie the new program to its caller (a program may
     * start its launcher and quit): mark the child so it skips the parent
     * watchdog, and do not register it for kill-on-exit below. */
    int n = 0;
    while (env.envp[n]) n++;
    env.envp[n] = strdup("HLE_DETACHED=1");  /* child_env_build keeps room */
    posix_spawn_file_actions_t fa;
    posix_spawn_file_actions_init(&fa);
    if (no_window)                     /* SW_HIDE: no console or window */
        for (int fd = 0; fd < 3; fd++)
            posix_spawn_file_actions_addopen(&fa, fd, "/dev/null", O_RDWR, 0);
    pid_t pid = -1;
    int rc = posix_spawn(&pid, host, &fa, NULL, argv, env.envp);
    posix_spawn_file_actions_destroy(&fa);
    hle_process_env_free(&env);
    if (rc != 0) {
        fprintf(stderr, "[hle_process] start neighbor %s failed: %s\n", host, strerror(rc));
        return 0;
    }
    if (pid_out) *pid_out = pid;
    return 1;
}

/* Child environment: what the guest promises to Win32 programs. */
static hle_child_env_t child_env_build(const char *cmdline, int no_window,
                                       const char *image_override) {
    hle_child_env_t out = { NULL, 0 };
    int n = 0;
    while (environ && environ[n]) n++;
    char **e = (char **)calloc((size_t)n + 7, sizeof *e);
    if (!e) return out;
    int m = 0;
    for (int i = 0; i < n; i++) {
        /* Drop the parent's own HLE_* / image markers: a multi-level spawn
         * (A->B->A) must see THIS level's values, not the inherited stale ones
         * (getenv returns the first match, so a duplicate would shadow ours). */
        const char *k = environ[i];
        if (!strncmp(k, "HLE_CHILD_CMDLINE=", 18) ||
            !strncmp(k, "HLE_PARENT_PID=", 15) ||
            !strncmp(k, "PCRECOMP_IMAGE=", 15) ||
            !strncmp(k, "HLE_NO_WINDOW=", 14) ||
            !strncmp(k, "HLE_DETACHED=", 13))
            continue;
        e[m++] = environ[i];
    }
    int inherited = m;
    char *cmd = (char *)malloc((cmdline ? strlen(cmdline) : 0) + 32);
    if (cmd) {
        snprintf(cmd, (cmdline ? strlen(cmdline) : 0) + 32, "HLE_CHILD_CMDLINE=%s", cmdline ? cmdline : "");
        e[m++] = cmd;
    }
    char *pp = (char *)malloc(64);
    if (pp) { snprintf(pp, 64, "HLE_PARENT_PID=%ld", (long)getpid()); e[m++] = pp; }
    const char *img = (image_override && *image_override) ? image_override : NULL;
    if (!img) {
        hle_process_image_path(g_image_buf, sizeof g_image_buf);
        img = g_image_buf[0] ? g_image_buf : NULL;
    }
    if (img && *img) {
        char *v = (char *)malloc(strlen(img) + 32);
        if (v) { snprintf(v, strlen(img) + 32, "PCRECOMP_IMAGE=%s", img); e[m++] = v; }
    }
    if (no_window) { char *nw = strdup("HLE_NO_WINDOW=1"); if (nw) e[m++] = nw; }
    e[m] = NULL;
    out.envp = e;
    out.inherited = inherited;
    return out;
}
hle_child_env_t hle_process_child_env(const char *cmdline, int no_window) {
    return child_env_build(cmdline, no_window, NULL);
}
hle_child_env_t hle_process_child_env_image(const char *cmdline, int no_window,
                                            const char *image) {
    return child_env_build(cmdline, no_window, image);
}
void hle_process_env_free(hle_child_env_t *e) {
    if (!e || !e->envp) return;
    for (int i = e->inherited; e->envp[i]; i++) free(e->envp[i]);
    free(e->envp);
    e->envp = NULL;
}
/* Optional watchdog: kill this process when its parent disappears. Off by
 * default, because Win32 launchers routinely exit before the game they
 * started; killing that game on the launcher's exit is wrong. */
static void *watch_parent(void *arg) {
    (void)arg;
    const char *v = getenv("HLE_PARENT_PID");
    long pid = v ? strtol(v, NULL, 10) : 0;
    if (pid <= 0) return NULL;
    for (;;) {
        if (kill((pid_t)pid, 0) != 0 && errno == ESRCH) _exit(0);
        sleep(1);
    }
    return NULL;
}
__attribute__((constructor)) static void start_watchdog(void) {
    if (!getenv("HLE_WATCH_PARENT")) return;
    if (!getenv("HLE_PARENT_PID") || getenv("HLE_DETACHED")) return;
    pthread_t t;
    pthread_attr_t a;
    pthread_attr_init(&a);
    pthread_attr_setdetachstate(&a, PTHREAD_CREATE_DETACHED);
    pthread_create(&t, &a, watch_parent, NULL);
    pthread_attr_destroy(&a);
}
