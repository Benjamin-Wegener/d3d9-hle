/* Regression for the first IDirect3DDevice9::SetRenderState after CreateDevice.
 *
 * The reported crash was not caused by a null device: CreateDevice succeeded,
 * the Metal backend was initialized, and the very first SetRenderState
 * dereferenced a stale device context (objects built against an older
 * d3d9_device_ctx_t layout). The general fix is dependency tracking in the
 * build (-MMD/-MP in host/Makefile), documented in
 * berichte/setrenderstate-absturz.md.
 *
 * This test has two independent jobs, both with values taken from the public
 * D3D9 semantics, not from the implementation:
 *   1. With a valid device (windowed, A8R8G8B8, D24S8, IMMEDIATE,
 *      HARDWARE_VERTEXPROCESSING|FPU_PRESERVE|MULTITHREADED) every render
 *      state is answered without a crash, and a state change is visible in
 *      real pixels (scissor test: inside red, outside green).
 *   2. An invalid device handle must be rejected honestly with
 *      D3DERR_INVALIDCALL instead of being dereferenced (defence in depth).
 */
#define RECOMP_GENERATED_CODE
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
#define W 32
#define H 32

/* Public D3D9 values (also listed in berichte/setrenderstate-absturz.md). */
#define D3DPRESENT_INTERVAL_IMMEDIATE   0x80000000u
#define D3DCREATE_HWVP                  0x00000040u
#define D3DCREATE_FPU_PRESERVE          0x00000002u
#define D3DCREATE_MULTITHREADED         0x00000004u
#define D3DRS_ZENABLE                   7u
#define D3DRS_ZWRITEENABLE              14u
#define D3DRS_SRCBLEND                  19u
#define D3DRS_DESTBLEND                 20u
#define D3DRS_CULLMODE                  22u
#define D3DRS_ZFUNC                     23u
#define D3DRS_ALPHABLENDENABLE          27u
#define D3DRS_SCISSORTESTENABLE         174u
#define D3DRS_COLORWRITEENABLE          168u
#define D3DRS_SRGBWRITEENABLE           4034u
#define D3DCLEAR_TARGET_Z              3u
#define D3DBLEND_ONE                    2u
#define D3DCMP_LESSEQUAL                4u

typedef struct { float x, y, z, w, r, g, b, a, u, v; } Vtx;
static Vtx vertex(float px, float py, float r, float g, float b) {
    Vtx v; memset(&v, 0, sizeof v);
    v.x = px / (float)W * 2.0f - 1.0f;
    v.y = 1.0f - py / (float)H * 2.0f;
    v.z = 0.5f; v.w = 1.0f;
    v.r = r; v.g = g; v.b = b; v.a = 1.0f;
    return v;
}
static void *G_copy(const void *src, size_t n) { void *p = hle_alloc(n); memcpy(p, src, n); return p; }
static uint32_t px(int x, int y) {
    uint32_t p = 0;
    hle_d3d9_metal_read_pixels(x, y, 1, 1, &p, 4);
    return p;
}
static void clear(uint32_t dev, uint32_t color) {
    uint32_t zr; float z = 1.0f; memcpy(&zr, &z, 4);
    call("IDirect3DDevice9::Clear", 7,
         (uint32_t[]){ dev, 0, 0, D3DCLEAR_TARGET_Z, color, zr, 0 });
}

int main(void) {
    recomp_host_init();
    win32hle_register(win32hle_d3d9);
    if (hle_d3d9_metal_enable() != 0) { ok("Metal backend available", 0); return 1; }
    uint32_t d3d9 = call("Direct3DCreate9", 1, (uint32_t[]){ 32 });
    if (!d3d9) { ok("Direct3DCreate9", 0); return 1; }

    D3DPRESENT_PARAMETERS *pp = (D3DPRESENT_PARAMETERS *)hle_alloc(sizeof(*pp));
    memset(pp, 0, sizeof(*pp));
    pp->BackBufferWidth = W; pp->BackBufferHeight = H;
    pp->BackBufferFormat = D3DFMT_A8R8G8B8; pp->BackBufferCount = 1;
    pp->Windowed = 1;
    pp->PresentationInterval = D3DPRESENT_INTERVAL_IMMEDIATE;
    pp->EnableAutoDepthStencil = 1; pp->AutoDepthStencilFormat = D3DFMT_D24S8;
    uint32_t *pDev = (uint32_t *)hle_alloc(4); *pDev = 0;
    uint32_t hr = call("IDirect3D9::CreateDevice", 7,
        (uint32_t[]){ d3d9, 0, D3DDEVTYPE_HAL, 0,
                      D3DCREATE_HWVP | D3DCREATE_FPU_PRESERVE | D3DCREATE_MULTITHREADED,
                      A(pp), A(pDev) });
    ok("CreateDevice(windowed, A8R8G8B8, D24S8, IMMEDIATE, HWVP|FPU|MT)",
       hr == D3D_OK && *pDev != 0);
    if (hr != D3D_OK || !*pDev) return 1;
    uint32_t dev = *pDev;

    /* Defence in depth: an invalid device handle must return the documented
     * error, not crash in OBJ_CTX(0). Without the guard this call dies with
     * EXC_BAD_ACCESS, so this assertion is non-vacuous. */
    uint32_t bad = call("IDirect3DDevice9::SetRenderState", 3,
                        (uint32_t[]){ 0u, D3DRS_SCISSORTESTENABLE, 1u });
    ok("null device -> D3DERR_INVALIDCALL", bad == D3DERR_INVALIDCALL);
    ok("valid device still works after null-device call",
       call("IDirect3DDevice9::SetRenderState", 3,
            (uint32_t[]){ dev, D3DRS_SCISSORTESTENABLE, 0u }) == D3D_OK);

    /* Real states with documented, valid values: each must be accepted. */
    static const uint32_t pairs[][2] = {
        { D3DRS_ZENABLE, 1u }, { D3DRS_ZWRITEENABLE, 1u },
        { D3DRS_ALPHABLENDENABLE, 0u }, { D3DRS_CULLMODE, 0u },
        { D3DRS_ZFUNC, D3DCMP_LESSEQUAL }, { D3DRS_SRCBLEND, D3DBLEND_ONE },
        { D3DRS_DESTBLEND, D3DBLEND_ONE }, { D3DRS_SCISSORTESTENABLE, 0u },
        { D3DRS_SRGBWRITEENABLE, 0u }, { D3DRS_COLORWRITEENABLE, 15u }
    };
    for (unsigned i = 0; i < sizeof pairs / sizeof pairs[0]; i++) {
        uint32_t r = call("IDirect3DDevice9::SetRenderState", 3,
                          (uint32_t[]){ dev, pairs[i][0], pairs[i][1] });
        char msg[96];
        snprintf(msg, sizeof msg, "SetRenderState(%u, %u) accepted", pairs[i][0], pairs[i][1]);
        ok(msg, r == D3D_OK);
    }

    /* A SetRenderState must be visible in pixels, not merely return D3D_OK.
     * Clear the target green, enable a left-half scissor, draw a red quad:
     * inside must be red, outside must stay green. These are independent
     * expectations from the public scissor semantics. */
    uint32_t bytes = 6 * sizeof(Vtx);
    Vtx quad[6] = { vertex(0,0,1,0,0), vertex(W,0,1,0,0), vertex(0,H,1,0,0),
                    vertex(0,H,1,0,0), vertex(W,0,1,0,0), vertex(W,H,1,0,0) };
    uint32_t *pVB = (uint32_t *)hle_alloc(4); *pVB = 0;
    ok("CreateVertexBuffer for scissor quad",
       call("IDirect3DDevice9::CreateVertexBuffer", 7,
            (uint32_t[]){ dev, bytes, 0, 0, D3DPOOL_MANAGED, A(pVB), 0 }) == D3D_OK && *pVB);
    uint32_t *pData = (uint32_t *)hle_alloc(4);
    call("IDirect3DVertexBuffer9::Lock", 5, (uint32_t[]){ *pVB, 0, bytes, A(pData), 0 });
    memcpy(hle_ptr(*pData), quad, bytes);
    call("IDirect3DVertexBuffer9::Unlock", 1, (uint32_t[]){ *pVB });
    call("IDirect3DDevice9::SetStreamSource", 5, (uint32_t[]){ dev, 0, *pVB, 0, sizeof(Vtx) });
    call("IDirect3DDevice9::SetFVF", 2, (uint32_t[]){ dev, 0 });

    clear(dev, 0xFF00FF00u);
    int32_t rect[4] = { 0, 0, 16, 32 };
    call("IDirect3DDevice9::SetScissorRect", 2, (uint32_t[]){ dev, A(G_copy(rect, sizeof rect)) });
    ok("SetRenderState(SCISSORTESTENABLE=1) accepted",
       call("IDirect3DDevice9::SetRenderState", 3,
            (uint32_t[]){ dev, D3DRS_SCISSORTESTENABLE, 1u }) == D3D_OK);
    call("IDirect3DDevice9::BeginScene", 1, (uint32_t[]){ dev });
    call("IDirect3DDevice9::DrawPrimitive", 4,
         (uint32_t[]){ dev, D3DPT_TRIANGLELIST, 0, 2 });
    call("IDirect3DDevice9::EndScene", 1, (uint32_t[]){ dev });
    ok("render state reached Metal: scissor inside red", px(8, 16) == 0xFFFF0000u);
    ok("render state reached Metal: scissor outside green", px(24, 16) == 0xFF00FF00u);
    if (px(8,16) != 0xFFFF0000u) printf("    inside got 0x%08X\n", px(8,16));
    if (px(24,16) != 0xFF00FF00u) printf("    outside got 0x%08X\n", px(24,16));

    /* Every one of the 256 public render-state slots must be answered once:
     * D3D_OK for an accepted value, D3DERR_INVALIDCALL for a forbidden value.
     * Any other return (or a crash) is a failure. */
    unsigned accepted = 0, rejected = 0, other = 0;
    for (uint32_t s = 0; s < 256; s++) {
        uint32_t r = call("IDirect3DDevice9::SetRenderState", 3,
                          (uint32_t[]){ dev, s, 0u });
        if (r == D3D_OK) accepted++;
        else if (r == D3DERR_INVALIDCALL) rejected++;
        else other++;
    }
    printf("render states: %u accepted, %u rejected, %u other\n", accepted, rejected, other);
    ok("all 256 states answered with D3D_OK or D3DERR_INVALIDCALL", other == 0);
    ok("a substantial number of states were processed", accepted >= 64);

    /* Restore default-ish writable state after the value storm and verify a
     * clear still lands in the render target with the exact requested colour. */
    static const uint32_t restore[][2] = {
        { D3DRS_ZENABLE, 1u }, { D3DRS_ZWRITEENABLE, 1u },
        { D3DRS_ZFUNC, D3DCMP_LESSEQUAL }, { D3DRS_ALPHABLENDENABLE, 0u },
        { D3DRS_SCISSORTESTENABLE, 0u }, { D3DRS_COLORWRITEENABLE, 15u },
        { D3DRS_SRGBWRITEENABLE, 0u }
    };
    for (unsigned i = 0; i < sizeof restore / sizeof restore[0]; i++)
        call("IDirect3DDevice9::SetRenderState", 3,
             (uint32_t[]){ dev, restore[i][0], restore[i][1] });
    clear(dev, 0xFF3366CCu);
    ok("exact clear colour after all states", px(16, 16) == 0xFF3366CCu);
    if (px(16,16) != 0xFF3366CCu) printf("    final got 0x%08X\n", px(16,16));

    call("IDirect3DDevice9::Release", 1, (uint32_t[]){ dev });
    printf(fails == 0 ? "test_d3d9_setrenderstate: OK\n"
                      : "test_d3d9_setrenderstate: FAILED\n");
    return fails != 0;
}
