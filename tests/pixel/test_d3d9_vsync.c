/* D3DPRESENT_INTERVAL_* validation + timing on the real Metal backend.
 * Expected values come from the public D3D9 rules (0..8, IMMEDIATE=0x80000000;
 * TWO..FOUR only fullscreen) and the documented 60 Hz refresh, not from the
 * implementation's own schedule. */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_vsync.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)
static uint64_t now_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_MONOTONIC, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}
static double g_last_cpu;
static uint64_t cpu_ns(void) {
    struct timespec ts; clock_gettime(CLOCK_PROCESS_CPUTIME_ID, &ts);
    return (uint64_t)ts.tv_sec * 1000000000ull + (uint64_t)ts.tv_nsec;
}

static D3DPRESENT_PARAMETERS *make_pp(uint32_t interval, uint32_t windowed) {
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->Windowed = windowed; pp->PresentationInterval = interval;
    return pp;
}
static uint32_t create_dev(uint32_t d3d9, uint32_t interval, uint32_t windowed) {
    uint32_t *out = (uint32_t *)hle_alloc(4); *out = 0;
    call("IDirect3D9::CreateDevice", 7,
         (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                       D3DCREATE_HARDWARE_VERTEXPROCESSING,
                       A(make_pp(interval, windowed)), A(out) });
    return *out;
}
static double measure(uint32_t dev, int n) {
    call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });
    uint64_t t0 = now_ns(), c0 = cpu_ns();
    for (int i = 0; i < n; i++)
        call("IDirect3DDevice9::Present", 5, (uint32_t[]){ dev, 0, 0, 0, 0 });
    g_last_cpu = (double)(cpu_ns() - c0) / 1e9;
    return (double)(now_ns() - t0) / 1e9;
}

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal backend", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    if (!d3d9) { ok("Direct3DCreate9", 0); return 1; }
    D3DCAPS9 *caps = (D3DCAPS9 *)hle_alloc(sizeof(*caps));
    memset(caps, 0, sizeof(*caps));
    call("IDirect3D9::GetDeviceCaps", 4, (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, A(caps) });
    ok("caps advertise the six public intervals", caps->PresentationIntervals == 0x8000000Fu);

    /* Every documented value: accepted in fullscreen; windowed only
     * DEFAULT/ONE/IMMEDIATE. A bogus 5 and 0xFFFFFFFF must be rejected. */
    static const uint32_t vals[] = { D3DPRESENT_INTERVAL_DEFAULT, D3DPRESENT_INTERVAL_ONE,
        D3DPRESENT_INTERVAL_TWO, D3DPRESENT_INTERVAL_THREE, D3DPRESENT_INTERVAL_FOUR,
        D3DPRESENT_INTERVAL_IMMEDIATE };
    for (size_t i = 0; i < sizeof(vals)/sizeof(vals[0]); i++) {
        uint32_t dev = create_dev(d3d9, vals[i], 0);
        ok("fullscreen interval accepted", dev != 0);
        int windowed_ok = (vals[i] == D3DPRESENT_INTERVAL_DEFAULT ||
                           vals[i] == D3DPRESENT_INTERVAL_ONE ||
                           vals[i] == D3DPRESENT_INTERVAL_IMMEDIATE);
        uint32_t *out = (uint32_t *)hle_alloc(4); *out = 0;
        uint32_t hr = call("IDirect3D9::CreateDevice", 7,
            (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                          D3DCREATE_HARDWARE_VERTEXPROCESSING,
                          A(make_pp(vals[i], 1)), A(out) });
        ok("windowed interval follows the public rule",
           (hr == D3D_OK) == (windowed_ok ? 1 : 0));
        if (!windowed_ok) ok("windowed rejection is INVALIDCALL", hr == D3DERR_INVALIDCALL);
    }
    static const uint32_t bad[] = { 5u, 0xFFFFFFFFu, 0x40000000u };
    for (size_t i = 0; i < sizeof(bad)/sizeof(bad[0]); i++) {
        uint32_t *out = (uint32_t *)hle_alloc(4); *out = 0;
        ok("invalid interval rejected",
           call("IDirect3D9::CreateDevice", 7,
                (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                              D3DCREATE_HARDWARE_VERTEXPROCESSING,
                              A(make_pp(bad[i], 0)), A(out) }) == D3DERR_INVALIDCALL);
    }

    const int N = 24;
    const double period = 1.0 / 60.0;
    uint32_t dev_imm = create_dev(d3d9, D3DPRESENT_INTERVAL_IMMEDIATE, 1);
    double t_imm = measure(dev_imm, N);
    printf("  IMMEDIATE: %.3f s wall, %.3f s CPU for %d presents\n", t_imm, g_last_cpu, N);
    ok("IMMEDIATE does not wait for refresh", t_imm < N * period * 0.5);

    uint32_t dev_one = create_dev(d3d9, D3DPRESENT_INTERVAL_ONE, 1);
    double t_one = measure(dev_one, N);
    printf("  ONE: %.3f s wall, %.3f s CPU for %d presents\n", t_one, g_last_cpu, N);
    ok("ONE waits for every refresh (headless too)", t_one >= (N - 1) * period * 0.7);

    uint32_t dev_two = create_dev(d3d9, D3DPRESENT_INTERVAL_TWO, 0);
    double t_two = measure(dev_two, N);
    printf("  TWO: %.3f s wall, %.3f s CPU for %d presents\n", t_two, g_last_cpu, N);
    ok("TWO waits two refreshes", t_two >= (N - 1) * 2.0 * period * 0.7);

    /* Reset and an additional swap chain use the same validation. */
    ok("Reset to IMMEDIATE", call("IDirect3DDevice9::Reset", 2,
        (uint32_t[]){ dev_one, A(make_pp(D3DPRESENT_INTERVAL_IMMEDIATE, 1)) }) == D3D_OK);
    uint32_t *psc = (uint32_t *)hle_alloc(4); *psc = 0;
    ok("CreateAdditionalSwapChain accepts ONE", call("IDirect3DDevice9::CreateAdditionalSwapChain", 3,
        (uint32_t[]){ dev_one, A(make_pp(D3DPRESENT_INTERVAL_ONE, 1)), A(psc) }) == D3D_OK && *psc);
    ok("CreateAdditionalSwapChain rejects TWO windowed",
       call("IDirect3DDevice9::CreateAdditionalSwapChain", 3,
            (uint32_t[]){ dev_one, A(make_pp(D3DPRESENT_INTERVAL_TWO, 1)), A(psc) }) == D3DERR_INVALIDCALL);
    ok("Reset rejects bogus 5", call("IDirect3DDevice9::Reset", 2,
        (uint32_t[]){ dev_one, A(make_pp(5u, 0)) }) == D3DERR_INVALIDCALL);

    uint32_t *ras = (uint32_t *)hle_alloc(8);
    call("IDirect3DDevice9::GetRasterStatus", 3, (uint32_t[]){ dev_one, 0, A(ras) });
    ok("raster vblank is boolean", ras[0] <= 1u);
    ok("raster scanline < 480", ras[1] < 480u);

    printf(fails == 0 ? "test_d3d9_vsync: OK\n" : "test_d3d9_vsync: FAILED\n");
    return fails != 0;
}
