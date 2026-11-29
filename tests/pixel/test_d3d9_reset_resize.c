/* Reset to a new resolution after the program released its default-pool
 * resources: the render target stays bound while it is released (as an options
 * menu does on "Accept"). Reset must succeed, drop the binding and give a
 * back buffer of the new size (public D3D9 Reset rules). */
#define RECOMP_GENERATED_CODE
#define _GNU_SOURCE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_metal.h"

const recomp_dispatch_entry_t recomp_dispatch_table[] = { {0,0} };
const uint32_t recomp_dispatch_count = 0;
static int fails;
static void ok(const char *w, int c) { printf("  [%s] %s\n", c ? "PASS" : "FAIL", w); if (!c) fails++; }
static uint32_t call(const char *n, int c, const uint32_t *a) { return hle_call_guest(hle_resolve(n), c, a); }
#define A(p) hle_va(p)

int main(void) {
    setvbuf(stdout, NULL, _IONBF, 0);
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
       (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) }) == 0u && *pd);
    if (!*pd) return 1;
    uint32_t dev = *pd;

    uint32_t *prt = (uint32_t *)hle_alloc(4); *prt = 0;
    call("IDirect3DDevice9::CreateRenderTarget", 9,
         (uint32_t[]){ dev, 16, 16, D3DFMT_A8R8G8B8, 0, 0, 0, A(prt), 0 });
    ok("CreateRenderTarget", *prt != 0);
    ok("SetRenderTarget", call("IDirect3DDevice9::SetRenderTarget", 3, (uint32_t[]){ dev, 0, *prt }) == 0u);

    pp->BackBufferWidth = 64; pp->BackBufferHeight = 48;
    ok("Reset refused while the program holds the render target",
       call("IDirect3DDevice9::Reset", 2, (uint32_t[]){ dev, A(pp) }) != 0u);
    call("IDirect3DSurface9::Release", 1, (uint32_t[]){ *prt });
    ok("Reset succeeds once it is released",
       call("IDirect3DDevice9::Reset", 2, (uint32_t[]){ dev, A(pp) }) == 0u);

    uint32_t *pbb = (uint32_t *)hle_alloc(4); *pbb = 0;
    call("IDirect3DDevice9::GetBackBuffer", 5, (uint32_t[]){ dev, 0, 0, 0, A(pbb) });
    uint32_t *desc = (uint32_t *)hle_alloc(32);
    memset(desc, 0, 32);
    if (*pbb) call("IDirect3DSurface9::GetDesc", 2, (uint32_t[]){ *pbb, A(desc) });
    ok("back buffer has the new size", desc[6] == 64 && desc[7] == 48);
    printf("    back buffer %ux%u\n", desc[6], desc[7]);

    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFFFF0000u, 0, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint32_t got = 0;
    hle_d3d9_metal_read_pixels(50, 40, 1, 1, &got, 4);
    ok("drawing reaches the new back buffer", got == 0xFFFF0000u);

    printf(fails == 0 ? "test_d3d9_reset_resize: OK\n" : "test_d3d9_reset_resize: FAILED\n");
    return fails != 0;
}
