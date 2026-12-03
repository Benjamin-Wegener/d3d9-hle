/*
 * hle_synctrace.h - opt-in lifecycle trace for the Win32 sync handles.
 *
 * Off by default. HLE_SYNCTRACE=1 logs handle alloc/close, thread create/end,
 * wait entry/return (INFINITE or long finite), event signals and file I/O to
 * stderr. The env var is read once at startup, so a running guest pays one
 * branch per traced call and no getenv. Nothing here changes guest behaviour.
 */
#ifndef HLE_SYNCTRACE_H
#define HLE_SYNCTRACE_H

#include <stdio.h>

extern int hle_synctrace_on;

#define SYNCTRACE(...) do {                                         \
    if (hle_synctrace_on) {                                         \
        fprintf(stderr, "[sync] " __VA_ARGS__);                     \
        fflush(stderr);                                             \
    }                                                               \
} while (0)

#endif /* HLE_SYNCTRACE_H */
