/*
 * hle_path.h - the game's data root, on top of hle_path.c's guest path mapping.
 *
 * The Windows-shaped paths handed to SHGetFolderPath etc. all live below one
 * host directory. PCRECOMP_DATA overrides it; otherwise it is
 * ~/Library/Application Support/pcrecomp/<program-hash>/ on macOS (and
 * $XDG_DATA_HOME/pcrecomp/<program-hash>, or ~/.local/share/..., elsewhere).
 * <program-hash> is FNV-1a(32) of hle_exe_path(), eight lowercase hex digits.
 *
 * This header is part of the allowed hle_path* surface; win32hle.h is shared
 * with the rest of the project and is intentionally not changed.
 */
#ifndef HLE_PATH_H
#define HLE_PATH_H

#include <stddef.h>

#ifdef __cplusplus
extern "C" {
#endif

enum {
    HLE_DATA_PROFILE = 0,
    HLE_DATA_ROAMING,
    HLE_DATA_LOCAL,
    HLE_DATA_DOCUMENTS,
    HLE_DATA_PROGRAMDATA,
    HLE_DATA_TEMP,
    HLE_DATA_COUNT
};

/* Host data root, created on demand. 1 = written, 0 = unavailable. */
int  hle_data_root(char *out, size_t n);

/* Guest data path -> host path. 1 = exists, 0 = mapped but absent,
 * -1 = not a data path (or an attempt to leave it with '..'). */
int  hle_data_host_path(const char *guest, char *out, size_t n);

/* The Windows-shaped guest path for one of the standard folders. */
const char *hle_data_guest_path(int id);
int  hle_data_guest_path_copy(int id, char *out, size_t n); /* length, 0 on error */

/* Create one standard folder (and its parents) in the data root.
 * 1 = the directory exists afterwards, 0 = it could not be created. */
int  hle_data_ensure_dir(int id);

/* PCRECOMP_REDIRECT_WRITES=1: redirect writes into the game's drive C: root
 * into the data root (via the hle_set_overlay machinery). Called lazily. */
void hle_data_overlay_init(void);

#ifdef __cplusplus
}
#endif

#endif /* HLE_PATH_H */
