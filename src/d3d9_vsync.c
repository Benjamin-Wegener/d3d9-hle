/*
 * d3d9_vsync.c - D3DPRESENT_INTERVAL_* timing from public D3D9 documentation.
 *
 * DEFAULT and ONE present on every refresh, TWO/THREE/FOUR every Nth refresh,
 * IMMEDIATE does not wait. With no window (test mode) the same schedule still
 * caps the frame rate, so headless runs cannot render unboundedly fast.
 */
#include <stdint.h>
#include <time.h>
#include "d3d9_vsync.h"

int d3d9_vsync_interval_valid(uint32_t interval, uint32_t windowed) {
    switch (interval) {
    case D3DPRESENT_INTERVAL_DEFAULT:
    case D3DPRESENT_INTERVAL_ONE:
    case D3DPRESENT_INTERVAL_IMMEDIATE: return 1;
    case D3DPRESENT_INTERVAL_TWO:
    case D3DPRESENT_INTERVAL_THREE:
    case D3DPRESENT_INTERVAL_FOUR: return windowed ? 0 : 1;
    default: return 0;
    }
}

uint64_t d3d9_vsync_period_ns(uint32_t interval, uint32_t refresh_hz) {
    if (interval == D3DPRESENT_INTERVAL_IMMEDIATE) return 0u;
    uint32_t every = 1u;
    switch (interval) {
    case D3DPRESENT_INTERVAL_DEFAULT:
    case D3DPRESENT_INTERVAL_ONE:    every = 1u; break;
    case D3DPRESENT_INTERVAL_TWO:    every = 2u; break;
    case D3DPRESENT_INTERVAL_THREE:  every = 3u; break;
    case D3DPRESENT_INTERVAL_FOUR:   every = 4u; break;
    default: every = 1u; break;     /* honest: no invented interval */
    }
    if (!refresh_hz) refresh_hz = 60u;
    return (uint64_t)1000000000ull * every / refresh_hz;
}

uint64_t d3d9_vsync_now_ns(void) {
    struct timespec ts;
    clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

void d3d9_vsync_wait(uint64_t *next_ns, uint64_t period_ns) {
    if (!next_ns) return;
    if (period_ns == 0u) { *next_ns = d3d9_vsync_now_ns(); return; }
    uint64_t now = d3d9_vsync_now_ns();
    if (*next_ns == 0u) *next_ns = now;
    while (now < *next_ns) {
        struct timespec req;
        uint64_t left = *next_ns - now;
        req.tv_sec = (time_t)(left / 1000000000ull);
        req.tv_nsec = (long)(left % 1000000000ull);
        nanosleep(&req, NULL);
        now = d3d9_vsync_now_ns();
    }
    while (*next_ns <= now) *next_ns += period_ns;
}

uint32_t d3d9_vsync_in_vblank(uint64_t next_ns, uint64_t period_ns) {
    if (period_ns == 0u || next_ns == 0u) return 1u;
    uint64_t now = d3d9_vsync_now_ns();
    if (now >= next_ns) return 1u;
    /* A short slice before the next present is the vertical blank. */
    uint64_t blank = period_ns / 16u;
    return (next_ns - now) <= blank ? 1u : 0u;
}
