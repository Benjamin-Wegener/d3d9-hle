/* IDirect3DDevice9::GetBackBuffer and IDirect3DSwapChain9::GetBackBuffer must
 * validate their parameters against the public D3D9 contract:
 *   - iBackBuffer must be a valid index (0 .. BackBufferCount-1)
 *   - Type must be D3DBACKBUFFER_TYPE_MONO (the HLE has no stereo chain)
 * An out-of-range index or a non-mono type is rejected with D3DERR_INVALIDCALL
 * instead of silently returning the only back buffer.
 * Also exercises the rest of the IDirect3DSwapChain9 interface (GetDevice,
 * GetDisplayMode, GetPresentParameters) which the device already delegates to.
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
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ D3D_SDK_VERSION });
    ok("Direct3DCreate9", d3d9 != 0);

    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 32; pp->BackBufferHeight = 32;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1; pp->Windowed = 1;
    uint32_t *pd = (uint32_t *)hle_alloc(4); *pd = 0;
    ok("CreateDevice", call("IDirect3D9::CreateDevice", 7,
       (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0, D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pd) }) == 0u && *pd);
    if (!*pd) return 1;
    uint32_t dev = *pd;

    uint32_t *pbb = (uint32_t *)hle_alloc(4);

    /* ---- Device::GetBackBuffer: valid request still works ---- */
    *pbb = 0;
    ok("Device GetBackBuffer(0,0,MONO) -> OK",
       call("IDirect3DDevice9::GetBackBuffer", 5,
            (uint32_t[]){ dev, 0, 0, D3DBACKBUFFER_TYPE_MONO, A(pbb) }) == D3D_OK && *pbb != 0);

    /* ---- Device::GetBackBuffer: iBackBuffer out of range -> INVALIDCALL ---- */
    *pbb = 0;
    ok("Device GetBackBuffer(iBackBuffer=1, count 1) -> INVALIDCALL",
       call("IDirect3DDevice9::GetBackBuffer", 5,
            (uint32_t[]){ dev, 0, 1, D3DBACKBUFFER_TYPE_MONO, A(pbb) }) == D3DERR_INVALIDCALL && *pbb == 0);

    /* ---- Device::GetBackBuffer: non-mono Type -> INVALIDCALL ---- */
    *pbb = 0;
    ok("Device GetBackBuffer(Type=LEFT) -> INVALIDCALL",
       call("IDirect3DDevice9::GetBackBuffer", 5,
            (uint32_t[]){ dev, 0, 0, D3DBACKBUFFER_TYPE_LEFT, A(pbb) }) == D3DERR_INVALIDCALL && *pbb == 0);
    *pbb = 0;
    ok("Device GetBackBuffer(Type=RIGHT) -> INVALIDCALL",
       call("IDirect3DDevice9::GetBackBuffer", 5,
            (uint32_t[]){ dev, 0, 0, D3DBACKBUFFER_TYPE_RIGHT, A(pbb) }) == D3DERR_INVALIDCALL && *pbb == 0);

    /* ---- Device::GetBackBuffer: bad swap chain index -> INVALIDCALL ---- */
    *pbb = 0;
    ok("Device GetBackBuffer(iSwapChain=3) -> INVALIDCALL",
       call("IDirect3DDevice9::GetBackBuffer", 5,
            (uint32_t[]){ dev, 3, 0, D3DBACKBUFFER_TYPE_MONO, A(pbb) }) == D3DERR_INVALIDCALL);

    /* ---- SwapChain interface: GetSwapChain + the delegated methods ---- */
    uint32_t *psc = (uint32_t *)hle_alloc(4); *psc = 0;
    ok("GetSwapChain(0)",
       call("IDirect3DDevice9::GetSwapChain", 3, (uint32_t[]){ dev, 0, A(psc) }) == D3D_OK && *psc);
    uint32_t sc = *psc;

    uint32_t *pdev2 = (uint32_t *)hle_alloc(4); *pdev2 = 0;
    ok("SwapChain GetDevice",
       call("IDirect3DSwapChain9::GetDevice", 2, (uint32_t[]){ sc, A(pdev2) }) == D3D_OK && *pdev2 == dev);

    D3DDISPLAYMODE *dm = (D3DDISPLAYMODE *)hle_alloc(sizeof(*dm));
    memset(dm, 0, sizeof(*dm));
    ok("SwapChain GetDisplayMode",
       call("IDirect3DSwapChain9::GetDisplayMode", 2, (uint32_t[]){ sc, A(dm) }) == D3D_OK &&
       dm->Width == 32 && dm->Height == 32);

    D3DPRESENT_PARAMETERS *ppx = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*ppx));
    memset(ppx, 0, sizeof(*ppx));
    ok("SwapChain GetPresentParameters",
       call("IDirect3DSwapChain9::GetPresentParameters", 2, (uint32_t[]){ sc, A(ppx) }) == D3D_OK &&
       ppx->BackBufferWidth == 32 && ppx->BackBufferCount == 1);

    /* ---- SwapChain::GetBackBuffer: valid + parameter validation ---- */
    *pbb = 0;
    ok("SwapChain GetBackBuffer(0,MONO) -> OK",
       call("IDirect3DSwapChain9::GetBackBuffer", 4,
            (uint32_t[]){ sc, 0, D3DBACKBUFFER_TYPE_MONO, A(pbb) }) == D3D_OK && *pbb != 0);
    *pbb = 0;
    ok("SwapChain GetBackBuffer(iBackBuffer=1) -> INVALIDCALL",
       call("IDirect3DSwapChain9::GetBackBuffer", 4,
            (uint32_t[]){ sc, 1, D3DBACKBUFFER_TYPE_MONO, A(pbb) }) == D3DERR_INVALIDCALL && *pbb == 0);
    *pbb = 0;
    ok("SwapChain GetBackBuffer(Type=RIGHT) -> INVALIDCALL",
       call("IDirect3DSwapChain9::GetBackBuffer", 4,
            (uint32_t[]){ sc, 0, D3DBACKBUFFER_TYPE_RIGHT, A(pbb) }) == D3DERR_INVALIDCALL && *pbb == 0);

    printf(fails == 0 ? "test_d3d9_backbuffer: OK\n" : "test_d3d9_backbuffer: FAILED\n");
    return fails != 0;
}