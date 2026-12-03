/*
 * test_d3d9_sampler_per_stage.c - sampler states belong to one texture stage.
 *
 * Public D3D9: D3DSAMP_* states are kept per sampler stage, and the default
 * addressing mode is D3DTADDRESS_WRAP. A game sets states for stage 0, then
 * for stage 1, and expects stage 0 to keep its own values. All drawing uses
 * public D3D9 calls; pixels are read back from the Metal render target.
 *
 * Texture: 2x1, texel 0 red, texel 1 blue, point filtered. A quad with
 * u = 1.0 .. 2.0 shows, at pixel column 16 (u = 1.25): WRAP -> texel 0 (red),
 * CLAMP -> texel 1 (blue). Column 48 (u = 1.75) is blue either way.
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
static void ok(const char *what, int cond) {
    printf("  [%s] %s\n", cond ? "PASS" : "FAIL", what);
    if (!cond) fails++;
}
static uint32_t call(const char *name, int n, const uint32_t *a) {
    return hle_call_guest(hle_resolve(name), n, a);
}
#define A(p) hle_va(p)

#define RED  0xFFFF0000u
#define BLUE 0xFF0000FFu

typedef struct { float x, y, z, rhw; uint32_t color; float u, v; } Vtx;

static uint32_t dev, vb;

static void set_samp(uint32_t stage, uint32_t type, uint32_t val) {
    call("IDirect3DDevice9::SetSamplerState", 4, (uint32_t[]){ dev, stage, type, val });
}

static uint32_t draw_and_read(uint32_t col, uint32_t row) {
    call("IDirect3DDevice9::Clear", 7, (uint32_t[]){ dev, 0, 0, 1, 0xFF000000u, 0x3F800000, 0 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4, (uint32_t[]){ dev, 5 /* TRIANGLESTRIP */, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    uint32_t *px = (uint32_t *)hle_alloc(64 * 64 * 4);
    hle_d3d9_metal_read_pixels(0, 0, 64, 64, px, 64 * 4);
    return px[row * 64 + col];
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal backend available", 0); return 1; }
    ok("Metal backend available", hle_d3d9_metal_is_active());

    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = 64; pp->BackBufferHeight = 64;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->EnableAutoDepthStencil = 1; pp->AutoDepthStencilFormat = D3DFMT_D24S8;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    uint32_t hr = call("IDirect3D9::CreateDevice", 7, (uint32_t[]){ d3d9, D3DADAPTER_DEFAULT, D3DDEVTYPE_HAL, 0,
                       D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) });
    ok("CreateDevice", hr == D3D_OK && *pDev);
    if (hr != D3D_OK || !*pDev) return 1;
    dev = *pDev;
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 22 /* CULLMODE */, 1 /* NONE */ });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7 /* ZENABLE */, 0 });

    uint32_t *pTex = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateTexture", 9, (uint32_t[]){ dev, 2, 1, 1, 0, D3DFMT_A8R8G8B8, D3DPOOL_MANAGED, A(pTex), 0 });
    uint32_t tex = *pTex;
    uint32_t *pLR = (uint32_t *)hle_alloc(8);
    call("IDirect3DTexture9::LockRect", 5, (uint32_t[]){ tex, 0, A(pLR), 0, 0 });
    ((uint32_t *)hle_ptr(pLR[1]))[0] = RED;
    ((uint32_t *)hle_ptr(pLR[1]))[1] = BLUE;
    call("IDirect3DTexture9::UnlockRect", 2, (uint32_t[]){ tex, 0 });

    Vtx v[4] = {
        {  0,  0, 0.5f, 1, 0xFFFFFFFFu, 1.0f, 0.5f },
        { 64,  0, 0.5f, 1, 0xFFFFFFFFu, 2.0f, 0.5f },
        {  0, 64, 0.5f, 1, 0xFFFFFFFFu, 1.0f, 0.5f },
        { 64, 64, 0.5f, 1, 0xFFFFFFFFu, 2.0f, 0.5f },
    };
    uint32_t *pVB = (uint32_t *)hle_alloc(4);
    call("IDirect3DDevice9::CreateVertexBuffer", 7, (uint32_t[]){ dev, sizeof v, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    vb = *pVB;
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ vb, 0, sizeof v, A(pData), 0 });
    memcpy(hle_ptr(*pData), v, sizeof v);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ vb });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, vb, 0, sizeof(Vtx) });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0x004u | 0x040u | 0x100u }); /* XYZRHW|DIFFUSE|TEX1 */
    call("IDirect3DDevice9::SetTexture", 3, (uint32_t[]){ dev, 0, tex });
    set_samp(0, 5, 1); set_samp(0, 6, 1); set_samp(0, 7, 0);   /* POINT, no mips */

    ok("default addressing is WRAP (u=1.25 -> texel 0)", draw_and_read(16, 32) == RED);
    ok("column 48 (u=1.75) is texel 1", draw_and_read(48, 32) == BLUE);

    set_samp(0, 1, 3);  /* stage 0 ADDRESSU = CLAMP */
    ok("stage 0 CLAMP: u=1.25 -> edge texel 1", draw_and_read(16, 32) == BLUE);

    set_samp(0, 1, 1);  /* back to WRAP */
    set_samp(1, 1, 3);  /* stage 1 CLAMP, set afterwards: must not touch stage 0 */
    set_samp(1, 2, 3);
    set_samp(1, 5, 2);  /* stage 1 LINEAR */
    set_samp(1, 6, 2);
    ok("stage 1 states do not change stage 0 (still WRAP, POINT)", draw_and_read(16, 32) == RED);

    set_samp(0, 1, 3);
    set_samp(1, 1, 1);  /* stage 1 WRAP set after stage 0 CLAMP */
    ok("stage 1 WRAP does not undo stage 0 CLAMP", draw_and_read(16, 32) == BLUE);

    printf(fails == 0 ? "test_d3d9_sampler_per_stage: OK\n" : "test_d3d9_sampler_per_stage: FAILED\n");
    return fails != 0;
}
