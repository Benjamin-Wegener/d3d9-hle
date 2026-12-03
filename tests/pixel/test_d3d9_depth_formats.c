/* Depth-format pixel test. Every format that CheckDeviceFormat reports with
 * D3DUSAGE_DEPTHSTENCIL must be really creatable and must perform a depth test
 * on the Metal render target -- both as an auto depth-stencil surface and as
 * an explicit CreateDepthStencilSurface bound with SetDepthStencilSurface.
 *
 * Expected values are independent of the implementation:
 *  - near green at z=0.2 must survive a far red quad at z=0.8 (LESSEQUAL),
 *  - D16 has ~1.5e-5 depth resolution, so z=0.5 and z=0.5+1e-5 compare equal
 *    there (red wins), while every 32-bit-float attachment distinguishes them
 *    (green stays). That detects a fake depth attachment. */
#define RECOMP_GENERATED_CODE
#include <stdint.h>
#include <stdio.h>
#include <string.h>
#include "win32hle.h"
#include "host.h"
#include "d3d9_hle.h"
#include "d3d9_caps.h"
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
#define W 32
#define H 32

typedef struct { float x, y, z, w, r, g, b, a, u, v; } V;
static V vertex(float px, float py, float z, float r, float g, float b) {
    V vtx;
    vtx.x = px / (float)W * 2.0f - 1.0f;
    vtx.y = 1.0f - py / (float)H * 2.0f;
    vtx.z = z; vtx.w = 1.0f;
    vtx.r = r; vtx.g = g; vtx.b = b; vtx.a = 1.0f;
    vtx.u = 0.0f; vtx.v = 0.0f;
    return vtx;
}
static uint32_t make_vb(const V *v, uint32_t n) {
    uint32_t bytes = (uint32_t)(sizeof(V) * n);
    uint32_t *pVB = (uint32_t *)hle_alloc(4), *pData = (uint32_t *)hle_alloc(4);
    *pVB = 0; *pData = 0;
    call("IDirect3DDevice9::CreateVertexBuffer", 7,
         (uint32_t[]){ 0, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 });
    if (!*pVB) { ok("CreateVertexBuffer", 0); return 0; }
    call("IDirect3DVertexBuffer9::Lock", 5,
         (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), v, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    return *pVB;
}
static void quad(uint32_t dev, float z, uint32_t color) {
    float r = ((color >> 16) & 0xFF) / 255.0f;
    float g = ((color >> 8) & 0xFF) / 255.0f;
    float b = (color & 0xFF) / 255.0f;
    V v[6] = {
        vertex(0, 0, z, r, g, b), vertex(W, 0, z, r, g, b), vertex(0, H, z, r, g, b),
        vertex(0, H, z, r, g, b), vertex(W, 0, z, r, g, b), vertex(W, H, z, r, g, b)
    };
    uint32_t vb = make_vb(v, 6);
    call("IDirect3DDevice9::SetStreamSource", 5,
         (uint32_t[]){ dev, 0, vb, 0, sizeof(V) });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0 });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
}
static uint32_t centre_pixel(void) {
    uint32_t px = 0;
    ok("Metal readback", hle_d3d9_metal_read_pixels(W / 2, H / 2, 1, 1, &px, 4) == 0);
    return px;
}
static void setup_depth_states(uint32_t dev) {
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 7, 1 });   /* ZENABLE */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 14, 1 });  /* ZWRITEENABLE */
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, 23, 4 });  /* ZFUNC LESSEQUAL */
}
static void clear_target_depth(uint32_t dev) {
    uint32_t z;
    float one = 1.0f;
    memcpy(&z, &one, 4);
    call("IDirect3DDevice9::Clear", 7,
         (uint32_t[]){ dev, 0, 0, D3DCLEAR_TARGET | D3DCLEAR_ZBUFFER | D3DCLEAR_STENCIL,
                       0xFF000000u, z, 0 });
}

/* Stencil REPLACE then EQUAL on the real 8-bit attachment: a fragment with
 * ref 0x5A must be written, a fragment with another ref must be rejected. */
static void stencil_pixel_test(uint32_t dev) {
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILENABLE, 1 });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILFUNC, D3DCMP_ALWAYS });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILFAIL, D3DSTENCILOP_KEEP });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILZFAIL, D3DSTENCILOP_KEEP });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILPASS, D3DSTENCILOP_REPLACE });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILREF, 0x5A });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILMASK, 0xFF });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILWRITEMASK, 0xFF });
    clear_target_depth(dev);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    quad(dev, 0.5f, 0xFF00FF00u);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });

    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILFUNC, D3DCMP_EQUAL });
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILPASS, D3DSTENCILOP_KEEP });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    quad(dev, 0.5f, 0xFFFF0000u);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    ok("stencil REPLACE wrote 0x5A; EQUAL accepts it",
       centre_pixel() == 0xFFFF0000u);

    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILREF, 0x00 });
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    quad(dev, 0.5f, 0xFF0000FFu);
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    ok("stencil EQUAL rejects a different ref", centre_pixel() == 0xFFFF0000u);
    call("IDirect3DDevice9::SetRenderState", 3, (uint32_t[]){ dev, D3DRS_STENCILENABLE, 0 });
}

static uint32_t create_device(uint32_t d3d9, uint32_t ds_fmt) {
    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->EnableAutoDepthStencil = 1; pp->AutoDepthStencilFormat = ds_fmt;
    uint32_t *pDev = (uint32_t *)hle_alloc(4);
    *pDev = 0;
    uint32_t hr = call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                      D3DCREATE_HARDWARE_VERTEXPROCESSING, A(pp), A(pDev) });
    ok("CreateDevice with reported depth format", hr == D3D_OK && *pDev != 0);
    return *pDev;
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal backend available", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    if (!d3d9) { ok("Direct3DCreate9", 0); return 1; }

    static const uint32_t ok_fmt[] = {
        D3DFMT_D16, D3DFMT_D24X8, D3DFMT_D32,
        D3DFMT_D32F_LOCKABLE, D3DFMT_D24S8, D3DFMT_D24FS8
    };
    static const uint32_t bad_fmt[] = { D3DFMT_D15S1, D3DFMT_D24X4S4 };
    for (size_t i = 0; i < sizeof(bad_fmt) / sizeof(bad_fmt[0]); i++) {
        uint32_t args[7] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                             D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, bad_fmt[i] };
        ok("unmappable format NOTAVAILABLE",
           call("IDirect3D9::CheckDeviceFormat", 7, args) == D3DERR_NOTAVAILABLE);
    }

    for (size_t i = 0; i < sizeof(ok_fmt) / sizeof(ok_fmt[0]); i++) {
        uint32_t fmt = ok_fmt[i];
        uint32_t args[7] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                             D3DUSAGE_DEPTHSTENCIL, D3DRTYPE_SURFACE, fmt };
        ok("format reported with DEPTHSTENCIL",
           call("IDirect3D9::CheckDeviceFormat", 7, args) == D3D_OK);
        uint32_t match[6] = { d3d9, 0, D3DDEVTYPE_HAL, D3DFMT_X8R8G8B8,
                              D3DFMT_A8R8G8B8, fmt };
        ok("CheckDepthStencilMatch agrees",
           call("IDirect3D9::CheckDepthStencilMatch", 6, match) == D3D_OK);

        uint32_t dev = create_device(d3d9, fmt);
        if (!dev) return 1;
        setup_depth_states(dev);
        clear_target_depth(dev);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        quad(dev, 0.2f, 0xFF00FF00u);   /* near green */
        quad(dev, 0.8f, 0xFFFF0000u);   /* far red, must fail the depth test */
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        ok("near green survives far red with this depth format",
           centre_pixel() == 0xFF00FF00u);

        /* Precision: only a real 16-bit attachment quantises 1e-5 away. */
        clear_target_depth(dev);
        call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
        quad(dev, 0.5f, 0xFF00FF00u);
        quad(dev, 0.50001f, 0xFFFF0000u);
        call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
        uint32_t px = centre_pixel();
        ok("depth precision matches the reported format",
           px == (fmt == D3DFMT_D16 ? 0xFFFF0000u : 0xFF00FF00u));

        /* Explicit depth-stencil surface must be backed by the same format. */
        uint32_t *pSurf = (uint32_t *)hle_alloc(4);
        *pSurf = 0;
        uint32_t hr = call("IDirect3DDevice9::CreateDepthStencilSurface", 9,
            (uint32_t[]){ dev, W, H, fmt, 0, 0, 0, A(pSurf), 0 });
        ok("CreateDepthStencilSurface", hr == D3D_OK && *pSurf != 0);
        if (*pSurf) {
            ok("SetDepthStencilSurface",
               call("IDirect3DDevice9::SetDepthStencilSurface", 2,
                    (uint32_t[]){ dev, *pSurf }) == D3D_OK);
            clear_target_depth(dev);
            call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
            quad(dev, 0.2f, 0xFF00FF00u);
            quad(dev, 0.8f, 0xFFFF0000u);
            call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
            ok("depth test works on the explicit surface",
               centre_pixel() == 0xFF00FF00u);
            /* Keep this surface bound: it is the depth/stencil target for the
             * stencil checks below. The device is released right afterwards. */
        }
        if (fmt == D3DFMT_D24S8 || fmt == D3DFMT_D24FS8) {
            stencil_pixel_test(dev);
        } else {
            call("IDirect3DDevice9::SetRenderState", 3,
                 (uint32_t[]){ dev, D3DRS_STENCILENABLE, 1 });
            ok("stencil without a stencil format is an honest error",
               call("IDirect3DDevice9::DrawPrimitive", 4,
                    (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 }) == D3DERR_NOTAVAILABLE);
            call("IDirect3DDevice9::SetRenderState", 3,
                 (uint32_t[]){ dev, D3DRS_STENCILENABLE, 0 });
        }
        call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    }

    printf(fails == 0 ? "test_d3d9_depth_formats: OK\n"
                      : "test_d3d9_depth_formats: FAILED\n");
    return fails != 0;
}
