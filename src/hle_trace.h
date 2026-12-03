/*
 * hle_trace.h - opt-in exit diagnostics for the win32hle layer.
 *
 * Off by default: a single global int is checked in shim_entry, so an
 * unmodified host pays one load and one branch per import. With
 * HLE_EXITDIAG=1 the last 512 HLE calls, the last 50 writes and processes,
 * the guest stack at exit, open handles, per-thread errors and the last 50
 * window messages are written to $HLE_EXITDIAG_DIR/exit-<pid>.txt.
 *
 * This is diagnostics only: it never changes guest-visible behaviour.
 */
#ifndef HLE_TRACE_H
#define HLE_TRACE_H

#include <stdint.h>

/* Set once at startup from HLE_EXITDIAG. No guest state is touched when 0. */
extern int hle_exitdiag_on;
static inline int hle_exitdiag_enabled(void) { return hle_exitdiag_on != 0; }

/* Called by shim_entry in host_lite.c. Returns a ring slot (>= 0) that must
 * be passed to hle_exitdiag_leave after the shim returned, or -1 when off. */
int  hle_exitdiag_enter(const char *name, uint32_t esp);
void hle_exitdiag_leave(int slot, uint32_t eax);

/* From kernel32.c's hle_set_last_error: the last error of this guest thread. */
void hle_exitdiag_last_error(uint32_t code);

/* Write the report. reason is a short cause ("hle_exit", "child", ...). */
void hle_exitdiag_flush(const char *reason, int code);

#endif /* HLE_TRACE_H */
