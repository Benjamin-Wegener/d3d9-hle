/* DrawPrimitiveUP into a 4x MSAA render target using a vertex declaration.
 *
 * Public D3D9 permits the fixed-function vertex format to be supplied either
 * by SetFVF or by SetVertexDeclaration (an FVF of 0 leaves the declaration in
 * effect).  DrawPrimitiveUP previously consulted only ctx->fvf: with a
 * declaration bound it created no pipeline, yet still returned D3D_OK.  The
 * backend drops draws without a pipeline, so the MSAA target kept its clear
 * colour.  This test uses the declaration-only path and reads the resolved
 * MSAA pixels back through the real Metal backend.
 *
 * Expected colours are taken from the public D3D9 clear/vertex-colour rules:
 * the clear colour is 0xFF00FF00, the vertex colour is 0xFFFF0000, and the
 * triangle interior must be exactly the vertex colour after MSAA resolve.
 *
 * Red/green evidence (same test source, HEAD device file vs fixed device file):
 *   before: red pixels: 0 of 1024
 *           [FAIL] DrawPrimitiveUP drew into MSAA target
 *           [FAIL] unsupported declaration reports D3DERR_INVALIDCALL
 *           test_d3d9_drawup_msaa: FAILED
 *   after:  red pixels: 496 of 1024
 *           [PASS] DrawPrimitiveUP drew into MSAA target
 *           [PASS] unsupported declaration reports D3DERR_INVALIDCALL
 *           test_d3d9_drawup_msaa: OK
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
static int fails;

static void *G_copy(const void *src, size_t n) { void *p = hle_alloc(n); memcpy(p, src, n); return p; }

static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}

static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

/* Pre-transformed vertex: XYZRHW + DIFFUSE, 20 bytes stride. */
typedef struct { float x, y, z, rhw; uint32_t color; } Vtx;
#define W 32
#define H 32

/* POSITIONT(float4) @0, COLOR(D3DCOLOR) @16, D3DDECL_END(). */
static uint32_t make_decl(uint32_t dev, uint8_t position_type) {
    D3DVERTEXELEMENT9 e[3];
    memset(e, 0, sizeof e);
    e[0].Stream = 0; e[0].Offset = 0;
    e[0].Type = position_type; e[0].Usage = D3DDECLUSAGE_POSITIONT;
    e[1].Stream = 0; e[1].Offset = 16;
    e[1].Type = D3DDECLTYPE_D3DCOLOR; e[1].Usage = D3DDECLUSAGE_COLOR;
    e[2].Stream = 0xFF; e[2].Type = D3DDECLTYPE_UNUSED;
    uint32_t *p = (uint32_t *)hle_alloc(4); *p = 0;
    ok("CreateVertexDeclaration", call("IDirect3DDevice9::CreateVertexDeclaration", 3,
        (uint32_t[]){ dev, A(G_copy(e, sizeof e)), A(p) }) == D3D_OK);
    return *p;
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal backend available", 0); return 1; }

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    ok("Direct3DCreate9", d3d9 != 0);
    if (!d3d9) return 1;

    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->Windowed = 1;
    uint32_t *pDev = (uint32_t *)hle_alloc(4); *pDev = 0;
    uint32_t hr = call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, 0,
                      D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) });
    ok("CreateDevice", hr == D3D_OK && *pDev != 0);
    if (!*pDev) { call("IDirect3D9::Release", 1, (uint32_t[]){ d3d9 }); return 1; }
    uint32_t dev = *pDev;

    /* The descriptor, not SetFVF, defines the vertex layout in this test. */
    ok("SetFVF 0 (use declaration)", call("IDirect3DDevice9::SetFVF", 2,
        (uint32_t[]){ dev, 0 }) == D3D_OK);
    uint32_t decl = make_decl(dev, D3DDECLTYPE_FLOAT4);
    ok("SetVertexDeclaration", decl != 0 && call("IDirect3DDevice9::SetVertexDeclaration", 2,
        (uint32_t[]){ dev, decl }) == D3D_OK);
    if (!decl) return 1;

    uint32_t *prt = (uint32_t *)hle_alloc(4); *prt = 0;
    hr = call("IDirect3DDevice9::CreateRenderTarget", 9,
        (uint32_t[]){ dev, W, H, D3DFMT_A8R8G8B8, 4, 0, 0, A(prt), 0 });
    ok("CreateRenderTarget MSAA 4x", hr == D3D_OK && *prt != 0);
    if (!*prt) return 1;
    uint32_t rt = *prt;
    ok("SetRenderTarget(MSAA)", call("IDirect3DDevice9::SetRenderTarget", 3,
        (uint32_t[]){ dev, 0, rt }) == D3D_OK);

    /* Clear the MSAA target to opaque green. */
    call("IDirect3DDevice9::SetRenderState", 3,
        (uint32_t[]){ dev, 7 /* D3DRS_ZENABLE */, 0 });
    call("IDirect3DDevice9::Clear", 7,
        (uint32_t[]){ dev, 0, 0, 1, 0xFF00FF00u, 0, 0 });

    /* Red triangle covering most of the target, pre-transformed (XYZRHW). */
    Vtx tri[3] = {
        {  0.0f,  0.0f, 0.5f, 1.0f, 0xFFFF0000u },
        { (float)W,  0.0f, 0.5f, 1.0f, 0xFFFF0000u },
        {  0.0f, (float)H, 0.5f, 1.0f, 0xFFFF0000u },
    };
    void *gpu_tri = G_copy(tri, sizeof tri);

    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    ok("DrawPrimitiveUP MSAA", call("IDirect3DDevice9::DrawPrimitiveUP", 5,
        (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 1, A(gpu_tri), 20 }) == D3D_OK);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    /* Metal resolves the MSAA texture; interior pixels keep the vertex colour. */
    uint32_t pixels[W * H];
    ok("Metal readback resolves MSAA", hle_d3d9_metal_read_pixels(0, 0, W, H, pixels, W * 4) == 0);
    uint32_t red_count = 0;
    for (uint32_t i = 0; i < W * H; i++)
        if (pixels[i] == 0xFFFF0000u) red_count++;
    printf("    red pixels: %u of %u\n", red_count, W * H);
    ok("DrawPrimitiveUP drew into MSAA target", red_count > 0);
    ok("outside triangle stays clear green", pixels[28 * W + 28] == 0xFF00FF00u);

    /* An unsupported declaration must fail with a real error, not a false OK. */
    uint32_t bad = make_decl(dev, D3DDECLTYPE_FLOAT1);
    ok("SetVertexDeclaration (unsupported FLOAT1)", bad != 0 &&
        call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, bad }) == D3D_OK);
    hr = call("IDirect3DDevice9::DrawPrimitiveUP", 5,
        (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 1, A(gpu_tri), 20 });
    printf("    unsupported declaration DrawPrimitiveUP hr=0x%08X\n", hr);
    ok("unsupported declaration reports D3DERR_INVALIDCALL", hr == D3DERR_INVALIDCALL);

    call("IDirect3DDevice9::SetRenderTarget", 3, (uint32_t[]){ dev, 0, 0 });
    call("IDirect3DDevice9::SetVertexDeclaration", 2, (uint32_t[]){ dev, decl });
    call("IDirect3DSurface9::Release", 1, (uint32_t[]){ rt });
    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    call("IDirect3D9::Release", 1, (uint32_t[]){ d3d9 });
    hle_d3d9_metal_shutdown_device();

    printf(fails == 0 ? "test_d3d9_drawup_msaa: OK\n" : "test_d3d9_drawup_msaa: FAILED\n");
    return fails != 0;
}
