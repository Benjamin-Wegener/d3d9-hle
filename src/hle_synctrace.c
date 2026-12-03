/*
 * hle_synctrace.c - the switch behind hle_synctrace.h.
 */
#define _GNU_SOURCE
#include <stdlib.h>
#include "hle_synctrace.h"

int hle_synctrace_on;

__attribute__((constructor)) static void hle_synctrace_init(void) {
    const char *v = getenv("HLE_SYNCTRACE");
    hle_synctrace_on = v && v[0] && v[0] != '0';
}
