/* Public D3DPRESENT_INTERVAL_* semantics (d3d9types.h). */
#ifndef WIN32HLE_D3D9_VSYNC_H
#define WIN32HLE_D3D9_VSYNC_H
#include <stdint.h>

#define D3DPRESENT_INTERVAL_DEFAULT   0x00000000u
#define D3DPRESENT_INTERVAL_ONE       0x00000001u
#define D3DPRESENT_INTERVAL_TWO       0x00000002u
#define D3DPRESENT_INTERVAL_THREE     0x00000004u
#define D3DPRESENT_INTERVAL_FOUR      0x00000008u
#define D3DPRESENT_INTERVAL_IMMEDIATE 0x80000000u
/* D3DCAPS9.PresentationIntervals bitmask of all implemented intervals. */
#define D3D9_PRESENT_INTERVALS_ALL 0x8000000Fu

/* Nanoseconds between two presents for an interval, 0 for IMMEDIATE. */
/* Public D3D9: windowed mode allows DEFAULT/ONE/IMMEDIATE only; TWO..FOUR
 * are legal for fullscreen. Returns 1 for a legal (interval, windowed) pair. */
int d3d9_vsync_interval_valid(uint32_t interval, uint32_t windowed);
uint64_t d3d9_vsync_period_ns(uint32_t interval, uint32_t refresh_hz);
uint64_t d3d9_vsync_now_ns(void);
/* Wait until the schedule allows the next present and advance it.
 * A caller that fell behind is not caught up with a burst. */
void d3d9_vsync_wait(uint64_t *next_ns, uint64_t period_ns);
/* Same schedule, seen by GetRasterStatus: 1 near the vertical blank. */
uint32_t d3d9_vsync_in_vblank(uint64_t next_ns, uint64_t period_ns);

#endif
