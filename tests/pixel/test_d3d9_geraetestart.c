/*
 * test_d3d9_geraetestart.c - Realer Metal Pixel-Test für den D3D9-Gerätestart:
 * Fenster (Windowed) anlegen, per Clear einen Pixel schreiben, aus Metal
 * auslesen, dann Reset (Größe/Format/Fenster) und erneut Pixel-Readback.
 *
 * Alle Zeichen erfolgen über echte D3D9-Aufrufe; der Framebuffer wird mit
 * hle_d3d9_metal_read_pixels() aus dem Metal-Render-Target ausgelesen. Kein
 * simuliertes Gerät, kein Software-Rasterizer, keine direkten Schreibvorgänge
 * ins Target.
 */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { { 0, 0 } };
const uint32_t recomp_dispatch_count = 0;

static int fails = 0;
static void ok(const char *name, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", name);
    if (!cond) fails++;
}

static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

#define W 64
#define H 64

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);

    if (hle_d3d9_metal_enable() != 0) {
        printf("  [FAIL] Metal backend nicht verf\u00fcgbar\n");
        return 1;
    }
    ok("Metal backend aktiv", hle_d3d9_metal_is_active());

    uint32_t a_create[1] = { 32 };           /* D3D_SDK_VERSION */
    uint32_t d3d9 = call("Direct3DCreate9", 1, a_create);
    ok("Direct3DCreate9", d3d9 != 0);

    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W;
    pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8;
    pp->BackBufferCount = 1;
    pp->MultiSampleType = 0;                 /* D3DMULTISAMPLE_NONE */
    pp->SwapEffect = D3DSWAPEFFECT_DISCARD;
    pp->hDeviceWindow = 0;                   /* kein echtes Fenster im HLE-Test */
    pp->Windowed = 1;
    pp->EnableAutoDepthStencil = 0;
    pp->AutoDepthStencilFormat = D3DFMT_UNKNOWN;
    pp->Flags = 0;
    pp->FullScreen_RefreshRateInHz = 0;
    pp->PresentationInterval = 0;

    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    uint32_t a_cdev[7] = {
        d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, 0,
        D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev)
    };
    uint32_t hr = call("IDirect3D9::CreateDevice", 7, a_cdev);
    ok("CreateDevice (windowed, A8R8G8B8)", hr == D3D_OK && *pDev != 0);
    if (hr != D3D_OK || *pDev == 0) return 1;
    uint32_t dev = *pDev;

    float z = 1.0f;
    uint32_t z_raw;
    memcpy(&z_raw, &z, 4);
    uint32_t pixels[W * H];

    /* Fenster: Clear zu Rot, Pixel aus Metal auslesen. */
    uint32_t red = 0xFFFF0000u;
    uint32_t a_clr[7] = { dev, 0, 0, D3DCLEAR_TARGET, red, z_raw, 0 };
    hr = call("IDirect3DDevice9::Clear", 7, a_clr);
    ok("Clear(Rot)", hr == D3D_OK);
    ok("Metal-Readback Fenster",
       hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
    int all_red = 1;
    for (int i = 0; i < W * H; i++) if (pixels[i] != red) { all_red = 0; break; }
    ok("alle Fenster-Pixel == 0xFFFF0000", all_red);
    if (!all_red) printf("    erstes Fehlpixel: 0x%08X\n", pixels[0]);

    /* Reset: kleinere Gr\u00f6ße, anderes Format, bleibt windowed. */
    D3DPRESENT_PARAMETERS *pp2 = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp2));
    memcpy(pp2, pp, sizeof(*pp));
    pp2->BackBufferWidth = 32;
    pp2->BackBufferHeight = 32;
    pp2->BackBufferFormat = D3DFMT_X8R8G8B8;
    pp2->Windowed = 1;
    uint32_t a_reset[2] = { dev, A(pp2) };
    hr = call("IDirect3DDevice9::Reset", 2, a_reset);
    ok("Reset (32x32, X8R8G8B8, windowed)", hr == D3D_OK);

    /* Nach dem Reset in die neue Größe clearen und auslesen. */
    uint32_t px2[32 * 32];
    uint32_t blue = 0xFF0000FFu;
    uint32_t a_clr2[7] = { dev, 0, 0, D3DCLEAR_TARGET, blue, z_raw, 0 };
    hr = call("IDirect3DDevice9::Clear", 7, a_clr2);
    ok("Clear nach Reset (Blau)", hr == D3D_OK);
    ok("Metal-Readback nach Reset",
       hle_d3d9_metal_read_pixels(0, 0, 32, 32, px2, 32 * 4) == 0);
    int all_blue = 1;
    for (int i = 0; i < 32 * 32; i++) if (px2[i] != blue) { all_blue = 0; break; }
    ok("alle Pixel nach Reset == 0xFF0000FF", all_blue);
    if (!all_blue) printf("    erstes Fehlpixel: 0x%08X\n", px2[0]);

    uint32_t a_rel[1] = { dev };
    call("IDirect3DDevice9::Release", 1, a_rel);
    a_rel[0] = d3d9;
    call("IDirect3D9::Release", 1, a_rel);
    hle_d3d9_metal_shutdown_device();

    printf(fails == 0 ? "test_d3d9_geraetestart: OK\n" : "test_d3d9_geraetestart: FEHLGESCHLAGEN\n");
    return fails != 0;
}
