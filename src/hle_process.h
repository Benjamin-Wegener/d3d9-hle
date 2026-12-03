/* Child-process environment shared by hle_process.c and kernel32.c. */
#ifndef HLE_PROCESS_H
#define HLE_PROCESS_H

#include <sys/types.h>   /* pid_t */

/* envp: NULL-terminated environment for the child. The first `inherited`
 * entries are the parent's own strings (not ours to free); the rest are owned
 * by this struct. Kept out of the pointer array, so a large or small parent
 * environment cannot corrupt it. envp is NULL when allocation failed. */
typedef struct {
    char **envp;
    int inherited;
} hle_child_env_t;

hle_child_env_t hle_process_child_env(const char *cmdline, int no_window);
/* Like hle_process_child_env, but the child's PCRECOMP_IMAGE is `image` (the
 * real PE of a separately-translated neighbor) instead of the parent's image. */
hle_child_env_t hle_process_child_env_image(const char *cmdline, int no_window,
                                            const char *image);
void hle_process_env_free(hle_child_env_t *e);

/* Resolve a separately-translated neighbor EXE (e.g. a launcher next to the
 * game). The starter records basename<TAB>host-binary in
 * <PCRECOMP_CACHE>/neighbors.txt; the neighbor's real PE is <image-dir>/<name>.
 * Returns 1 and fills host_out (the cached host binary to exec) and image_out
 * (the neighbor PE for PCRECOMP_IMAGE), or 0 (weak fallback) if none. */
int hle_process_neighbor_image(const char *app, const char *cmdline,
                               char *host_out, size_t host_n,
                               char *image_out, size_t image_n);

/* Resolve a cached neighbor and START it as a second host process (own PID,
 * own image, guest command line). Used by ShellExecuteA/W. Returns 1 and sets
 * pid_out on success, 0 otherwise. */
int hle_process_start_neighbor(const char *app, const char *cmdline,
                               int no_window, pid_t *pid_out);

#endif
